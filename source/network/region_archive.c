/*
	Copyright (c) 2022 ByteBit/xtreme8000

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CavEX is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CavEX.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "../tps_observer.h"
tps_callback region_tps_observe;
tps_save_callback region_tps_save;

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <m-lib/m-string.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h> // per-chunk timestamp table stamps (epoch seconds)
#include <zlib.h>
#ifdef _WIN32
#include <direct.h> // _mkdir (M5: on-demand DIM-1/region creation)
#include <io.h>
#else
#include <unistd.h>
// devkitPPC's newlib hides these POSIX declarations under -std=c99 -pedantic.
FILE* fdopen(int fd, const char* mode);
int fileno(FILE* f);
int fsync(int fd);
#endif

/* ROUND 5 FIX: the region I/O helper is created through the portable thread
 * layer (source/platform/thread.h) rather than raw LWP_CreateThread/
 * pthread_create, so a failure to spawn it is counted by
 * thread_create_failure_count() -- the counter the Wii hang report already
 * dumps -- instead of being visible only as "the async path never armed".
 * thread.h also pulls in <ogc/cond.h> on the Wii, which is where cond_t
 * lives (gccore.h stops at mutex_t). */
#include "../platform/thread.h"
#include "../platform/g9_worst_tick.h"
#include "../platform/service_observer.h"

#include "../cNBT/nbt.h"
#include "../block/bed_meta.h" // bed_meta_from_legacy (save version 5)
#include "../block/blocks_data.h"
#include "../platform/mem2.h"
#include "../platform/time.h"
#include "../platform/hw_telemetry.h"

#include "region_archive.h"
#ifdef PLATFORM_WII
#include "save_path.h"
#endif
#include "../item/item_nbt.h"
#include "entity_archive.h"
#include "server_world.h"
#include "spawner_mob_id.h" // spawner_mob_to_id (FH-17 migration) -- dependency-light, not spawner.h
#include "tile_entities_nbt.h"

/* Server-thread recovery budget. Repeated sightings conservatively consume
 * it too: never create more debris while removal/interruption is unresolved. */
static unsigned s_quarantine_incomplete_seen;
static char s_open_failure[128];
static bool s_open_storage_refused;
static w_coord_t s_open_refusal_x, s_open_refusal_z;
bool region_archive_open_storage_refusal(w_coord_t* x, w_coord_t* z) {
	*x = s_open_refusal_x;
	*z = s_open_refusal_z;
	return s_open_storage_refused;
}
void region_archive_recovery_session_begin(void) {
	s_quarantine_incomplete_seen = 0;
}
const char* region_archive_open_failure(void) {
	return s_open_failure;
}
void region_archive_clear_open_failure(void) {
	s_open_failure[0] = 0;
	s_open_storage_refused = false;
}
void (*region_archive_test_recovery_synced)(struct region_archive* ra);
static unsigned s_recovery_fault;
void region_archive_test_recovery_fault(unsigned point) { s_recovery_fault = point; }
static bool region_recovery_fault(unsigned point) {
	if(s_recovery_fault != point) return false;
	s_recovery_fault = 0;
	errno = point == 4 || point == 5 || point == 9 ? ENOMEM : EIO;
	return true;
}
static void region_result(struct region_archive* ra,
	enum region_archive_result result, const char* reason) {
	ra->recovery_storage_refused = false;
	ra->result = result;
	ra->result_reason = reason;
}
enum region_archive_result region_archive_result(const struct region_archive* ra) {
	return ra->result;
}
static void region_make_dir(const char* path);
static FILE* region_open_exclusive(const char* path);
static bool region_durable(FILE* f);
static bool region_quarantine_slot(struct region_archive* ra, size_t k,
	const char* reason);

/* Optional elapsed I/O attribution, enabled before the server thread starts.
 * READ, PARSE, GET (inclusive), COMPRESS, COMMIT, SYNC, PRESERVE.
 * PRESERVE (round 3, 2026-09-08) is the chest-sort lossless preservation block
 * inside region_archive_set_chunk: the scope walk, the merge clone, the
 * per-tag preserve rebuild and the whole-record no-op compare. It sits BETWEEN
 * the read-back (READ/PARSE, charged by region_archive_read_chunk_nbt) and the
 * encode (COMPRESS), and it deliberately does NOT nest either of them, so the
 * seven slots stay additive. Before this it was charged to nothing at all and
 * showed up only as un-instrumented srv.SAVE/srv.EVICT time (the bisect
 * report's "un-instrumented set_chunk", 38 us of the 87 us per call on PC). */
static bool s_region_profile;
static uint32_t s_region_us[7];
void region_archive_work_profile_enable(bool enabled) { s_region_profile = enabled; }
bool region_archive_work_profile_enabled(void) { return s_region_profile; }
/* Still SIX for the heartbeat: world_us[] is 14 wide and its width is pinned by
 * a CAPTURED real-Wii reference line (tests/fixtures/ref_heartbeat_de7dd71_
 * tick200.ndjson) and by test_send_legacy_heartbeat_wire_identical's
 * independently generated byte-length + FNV hash. Growing the legacy heartbeat
 * to publish a measurement slot would mean editing captured evidence, so
 * PRESERVE is published through region_archive_journal_stats (slot 12) and the
 * TPS observer instead -- neither of which is part of that wire schema. */
/* lava-aabb-0924/H1: save-failure publication (region_archive.h). Written on
 * the saving thread, read on main by emit_hw_heartbeat: relaxed atomics, no
 * lock, no allocation. */
static uint32_t s_save_fail_count;
/* g9-savemiss-1009: any save failure or failed deferred IO op, anywhere,
 * invalidates every armed read-back watch (conservative, process-wide). */
static uint32_t s_rb_fail_epoch;
static uint32_t s_rb_token_next = 1; /* 32-bit: PPC32 has no 8-byte atomics */
static void (*s_map_invalidate)(uint32_t, w_coord_t, w_coord_t);
static uint32_t s_map_worker_epoch, s_map_cold_epoch;
static void region_map_note_change(struct region_archive* ra, size_t index);
static uint32_t region_map_pin_skip(const struct region_archive* ra,
	uint32_t offset, uint32_t sectors);
static void region_map_cancel_hash(uint32_t hash);
/* CKPT-ORDER: see region_archive_undo_hooks in the header. */
static bool (*s_undo_before_write)(struct region_archive* ra, w_coord_t x,
	w_coord_t z);
static bool (*s_undo_before_publish)(void);
/* Pure-T1 1-slot handoff: when region_archive_set_chunk already read the
 * exact framed record during read-back preservation, region_archive_read_stored
 * reuses those bytes for ckpt_undo instead of reading the same sector twice. */
static struct {
	const struct region_archive* ra;
	w_coord_t x, z;
	uint32_t value;
	struct buffer* buf;
} s_undo_framed;
void region_archive_undo_hooks(
	bool (*before_write)(struct region_archive* ra, w_coord_t x, w_coord_t z),
	bool (*before_publish)(void)) {
	s_undo_before_write = before_write;
	s_undo_before_publish = before_publish;
}

/* EVERY in-memory change of an index entry after open goes through here, so
 * a read-back watch on that entry can never outlive the record it names. */
static void region_offset_store(struct region_archive* ra, size_t index,
	uint32_t value) {
	if(__atomic_load_n(&ra->rb_token, __ATOMIC_ACQUIRE) && ra->rb_index == index)
		__atomic_store_n(&ra->rb_token, 0, __ATOMIC_RELEASE);
	if(ra->offsets[index] != value) region_map_note_change(ra, index);
	ra->offsets[index] = value;
}
static uint32_t s_save_fail_stage = RSF_NONE;
static uint32_t s_save_fail_sub = 0;
static uint32_t s_save_skip_unchanged;
static const struct {
	const char* name;
	enum region_save_fail_stage stage;
} s_save_fail_stage_names[] = {
	{"contains", RSF_CONTAINS},
	{"readback_parse", RSF_READBACK_PARSE},
	{"preserve_scope", RSF_PRESERVE_SCOPE},
	{"preserve_clone", RSF_PRESERVE_CLONE},
	{"preserve_level", RSF_PRESERVE_LEVEL},
	{"tile_entity_preserve", RSF_TILE_ENTITY_PRESERVE},
	{"entity_preserve", RSF_ENTITY_PRESERVE},
	{"field_clone", RSF_FIELD_CLONE},
	{"preserve_replace", RSF_PRESERVE_REPLACE},
	{"preserve_lossless", RSF_PRESERVE_LOSSLESS},
	{"preserve_compare", RSF_PRESERVE_COMPARE},
	{"preserve", RSF_PRESERVE},
	{"compress", RSF_COMPRESS},
	{"commit", RSF_COMMIT},
	{"tile_entity_gather", RSF_TILE_ENTITY_GATHER},
	{"entity_gather", RSF_ENTITY_GATHER},
	{"archive_open", RSF_ARCHIVE_OPEN},
	{"retiring_reserve", RSF_RETIRING_RESERVE},
	{"archive_sync", RSF_ARCHIVE_SYNC},
	{"archive_close", RSF_ARCHIVE_CLOSE},
	{"archive_publish", RSF_ARCHIVE_PUBLISH},
	{"entity_retire", RSF_ENTITY_RETIRE},
	{"file_closed", RSF_FILE_CLOSED},
	{"tile_entity_build", RSF_TILE_ENTITY_BUILD},
	{"entity_build", RSF_ENTITY_BUILD},
};
void region_save_failure_note(const char* stage) {
	enum region_save_fail_stage st = RSF_OTHER;
	if(stage) {
		for(size_t k = 0; k < sizeof(s_save_fail_stage_names)
								  / sizeof(s_save_fail_stage_names[0]);
			k++)
			if(!strcmp(stage, s_save_fail_stage_names[k].name)) {
				st = s_save_fail_stage_names[k].stage;
				break;
			}
	}
	uint32_t sub = st == RSF_ENTITY_PRESERVE
		? (uint32_t)chunk_entities_preserve_last_fail() : 0;
	__atomic_store_n(&s_save_fail_sub, sub, __ATOMIC_RELAXED);
	__atomic_store_n(&s_save_fail_stage, (uint32_t)st, __ATOMIC_RELAXED);
	__atomic_fetch_add(&s_save_fail_count, 1u, __ATOMIC_RELAXED);
	__atomic_fetch_add(&s_rb_fail_epoch, 1u, __ATOMIC_RELAXED);
}
/* IMP-QUIT-UNSAVABLE: the stage's log name (the same strings the save path
 * notes), so the quit-anyway log names WHY a chunk could not be saved. */
const char* region_save_failure_stage_name(enum region_save_fail_stage stage) {
	for(size_t k = 0; k < sizeof(s_save_fail_stage_names)
							  / sizeof(s_save_fail_stage_names[0]);
		k++)
		if(s_save_fail_stage_names[k].stage == stage)
			return s_save_fail_stage_names[k].name;
	return stage == RSF_NONE ? "none" : "other";
}
uint32_t region_save_failure_count(void) {
	return __atomic_load_n(&s_save_fail_count, __ATOMIC_RELAXED);
}
enum region_save_fail_stage region_save_failure_stage(void) {
	return (enum region_save_fail_stage)__atomic_load_n(&s_save_fail_stage,
														__ATOMIC_RELAXED);
}
uint32_t region_save_failure_sub(void) {
	return __atomic_load_n(&s_save_fail_sub, __ATOMIC_RELAXED);
}
uint32_t region_save_skip_unchanged_count(void) {
	return __atomic_load_n(&s_save_skip_unchanged, __ATOMIC_RELAXED);
}

void region_archive_work_stats(uint32_t out[6]) {
	for(int i = 0; i < 6; i++) out[i] = __atomic_load_n(&s_region_us[i], __ATOMIC_RELAXED);
}

/* Journaled-publication census (see region_archive.h). Always compiled: the
 * counters are a handful of relaxed adds on a path that already does file I/O,
 * and the round-1 review showed the numbers are not derivable after the fact. */
static uint32_t s_journal_stat[32];
static void journal_stat(int slot, uint32_t n) {
	__atomic_fetch_add(&s_journal_stat[slot], n, __ATOMIC_RELAXED);
}
void region_archive_journal_stats(uint32_t out[24]) {
	/* Slot 3 ("journals") is the round-3 IN-PLACE record rewrite -- it pays
	 * no create/rename/remove of its own; it is charged here for continuity
	 * with the round-2 name, not because it still costs a directory
	 * transaction. Slots 13/14 are the two directory-transaction costs round
	 * 3 actually amortizes down to ONE per handle: region_journal_open's
	 * create + fsync + remove + rename (slot 13, once per WRITING handle) and
	 * region_journal_close's remove at destroy (slot 14, once per handle that
	 * retired cleanly). journals/publishes is the in-place-rewrite ratio;
	 * publishes/(opens+destroys) is the amortization the round-3 doc claims. */
	for(int i = 0; i < 12; i++)
		out[i] = __atomic_load_n(&s_journal_stat[i], __ATOMIC_RELAXED);
	/* Slot 12 mirrors the PRESERVE elapsed-microsecond accumulator so the one
	 * instrument the legacy heartbeat cannot carry still reaches a Wii run's
	 * census line. Zero on PC, where region_work_start/_end are no-ops and the
	 * TPS observer's nested slot is the source. */
	out[12] = __atomic_load_n(&s_region_us[6], __ATOMIC_RELAXED);
	for(int i = 13; i < 24; i++)
		out[i] = __atomic_load_n(&s_journal_stat[i], __ATOMIC_RELAXED);
}
/* Slots 24-31: the save-path attribution (see region_archive.h). */
void region_archive_journal_stats_ex(uint32_t out[8]) {
	for(int i = 0; i < 8; i++)
		out[i] = __atomic_load_n(&s_journal_stat[24 + i], __ATOMIC_RELAXED);
}
/* Slots 10/11: how often region_archive_set_chunk ran the preservation merge
 * at all, and how often that merge took the cheap path (nothing foreign in the
 * stored record). Without the pair the PRESERVE microseconds cannot be turned
 * into a per-call number, and the short-path predicate cannot be shown to fire. */
#define RJ_PRESERVE_CALLS 10
#define RJ_PRESERVE_SHORT 11
/* Slots 13/14 (round 3 fix round, item 1): journal HANDLE opens and destroys
 * -- the two costs that stay per-publication would otherwise hide. Slot 3
 * ("journals") counts in-place record rewrites, which cost 3 fsyncs and ZERO
 * directory transactions; a writing handle still pays one create + fsync +
 * remove + rename at region_journal_open (slot 13) and one remove at
 * region_journal_close (slot 14), same as before round 3 -- just once per
 * HANDLE instead of once per publication. */
#define RJ_JOURNAL_OPENS 13
#define RJ_JOURNAL_DESTROYS 14
/* Slots 15-18 (round 4, 2026-09-08): the pre-save READ-BACK and what replaced
 * it. 15 counts the set_chunk calls that still read the stored record back
 * (an SD read + inflate + parse of the whole ~80 KB chunk on the Wii); 16
 * counts the ones the CANONICAL flag let skip it outright. 17 is how many
 * canonical records this layer published -- the supply side of 16 -- and 18 is
 * the payload byte volume the batch measurement needs alongside the fsync
 * (slot 4), journal-record (3) and header-sector (2) counts. */
#define RJ_READ_BACKS 15
#define RJ_CANON_SKIPS 16
#define RJ_CANON_WRITES 17
#define RJ_PAYLOAD_BYTES 18
/* Slots 19-22 (round 5, 2026-09-08): the region I/O helper thread. 19 is its
 * cumulative BUSY microseconds and 20 the longest SINGLE publication it ran --
 * both Wii-only, like slot 12, because region_work_start deliberately does not
 * link the platform clock into the standalone PC archive tests; the Wii
 * heartbeat per-second figure is a subtraction of consecutive slot-19 reads.
 * 21 counts publications that ran ON the helper (portable -- this is what
 * proves the fsyncs left the server thread) and 22 counts the times a server
 * entry point actually had to WAIT for it (portable -- the contention the
 * single SD device imposes, and the number that says whether the hand-off is
 * buying anything). */
/* Which caller reached a publication. The COMMIT-charged sites are the ones
 * that were previously invisible to REGION_COMMIT: batch_end already charged
 * itself, but the sync/destroy sites charged only REGION_SYNC (or nothing),
 * which is why the PC harness read region_commit near zero while the real Wii
 * still spent 54 s there. IMMEDIATE/OVERFLOW run INSIDE
 * region_archive_set_chunk's own REGION_COMMIT window, so they must not open a
 * second one -- nested[] would count the interval twice. */
enum region_publish_site {
	RP_BATCH_END = 5, RP_SYNC = 6, RP_DESTROY = 7,
	RP_IMMEDIATE = 8, RP_OVERFLOW = 9,
};
/* Standalone PC archive tests deliberately do not link the platform clock.
 * This counter is a real-Wii instrument; it adds no clock dependency there. */
static ptime_t region_work_start(void) {
#ifdef PLATFORM_WII
	return s_region_profile ? time_get() : (ptime_t){0};
#else
	return (ptime_t){0};
#endif
}
static void region_work_end(int part, ptime_t start) {
#ifdef PLATFORM_WII
	if(s_region_profile)
		__atomic_fetch_add(&s_region_us[part],
			(uint32_t)(time_diff_s(start, time_get()) * 1e6f), __ATOMIC_RELAXED);
#else
	(void)part;
	(void)start;
#endif
}

// Capture the current native thread handle into `out`. Called by
// region_archive_create to pin the owner thread; called again by every
// get/set under assert() to verify.
static void region_archive_capture_owner_thread(struct region_archive* ra) {
	assert(ra);
#ifdef PLATFORM_WII
	ra->owner_thread = LWP_GetSelf();
#else
	ra->owner_thread = (unsigned long)pthread_self();
#endif
}

static void region_map_note_change(struct region_archive* ra, size_t index) {
#ifdef PLATFORM_WII
	bool owner = LWP_GetSelf() == ra->owner_thread;
#else
	bool owner = (unsigned long)pthread_self() == ra->owner_thread;
#endif
	if(!owner) {
		/* Legacy helper rollback must not call a server-owned cache. */
		__atomic_fetch_add(&s_map_worker_epoch, 1u, __ATOMIC_RELEASE);
		return;
	}
	if(!s_map_invalidate) return;
	s_map_invalidate(ra->path_hash,
		ra->x * REGION_SIZE + (w_coord_t)(index % REGION_SIZE),
		ra->z * REGION_SIZE + (w_coord_t)(index / REGION_SIZE));
}

// Debug-only invariant: every region_archive_{get,set}_blocks must run
// on the same thread that called region_archive_create. libfat (Wii) is
// not safe to use across the same FILE* from multiple threads; we don't
// hold a mutex, so violating this corrupts the .mcr file silently.
// Release builds (-DNDEBUG) skip the check entirely.
#ifndef NDEBUG
static void region_archive_assert_owner(struct region_archive* ra) {
	assert(ra);
#ifdef PLATFORM_WII
	assert(LWP_GetSelf() == ra->owner_thread
		   && "region_archive access from non-owner thread; libfat is not "
			  "thread-safe across the same FILE* and ra->file would corrupt");
#else
	assert((unsigned long)pthread_self() == ra->owner_thread
		   && "region_archive access from non-owner thread");
#endif
}
#else
#define region_archive_assert_owner(ra) ((void)0)
#endif

#define CHUNK_EXISTS(offset, sectors) ((offset) >= 2 && (sectors) >= 1)

/* Region offsets are 24-bit sector numbers, but Wii/newlib and Windows use a
 * 32-bit long for fseek. Validate the entire allocation before the size_t
 * multiply: a preserved corrupt claim can otherwise wrap on Wii and redirect a
 * copy-on-write payload into the region header. */
static bool region_sector_range_seekable(uint32_t offset, uint32_t sectors) {
	uint64_t end_sector = (uint64_t)offset + (uint64_t)sectors;
	uint64_t bytes = end_sector * (uint64_t)REGION_SECTOR_SIZE;
	return bytes <= (uint64_t)SIZE_MAX && bytes <= (uint64_t)LONG_MAX;
}

#ifdef CAVEWII_REGION_ARCHIVE_TEST
bool region_archive_test_sector_range_seekable(uint32_t offset,
										   uint32_t sectors) {
	return region_sector_range_seekable(offset, sectors);
}
/* Also needed by the salvage-flush injection during OPEN, which runs well
 * above the definition further down. */
static bool region_archive_test_should_fail(
	enum region_archive_test_fail_stage stage);
#endif

/* How many torn index entries we are willing to REPAIR ON DISK in one open.
 * A crash mid-write tears one entry; anything beyond a handful means the file
 * itself is truncated or damaged, and entry-by-entry repair would irreversibly
 * erase most of a real user's region header. Past this we salvage in memory
 * only and leave the header for a real recovery tool. */
#define REGION_SALVAGE_PERSIST_MAX 4

/* T1 measurement instrumentation (2026-08-24 Wii-only world-load-stall
 * investigation, docs/resource_lessons_review_2026-08-24.md section (b)).
 * Process-lifetime counters, mirroring the existing s_dbg_rt_us/
 * g_srv_tick_* debug-counter shape (server_local.c) -- plain statics are
 * fine because every region_archive_* call is asserted single-threaded onto
 * server_local_thread (region_archive_assert_owner). Exposed read-only via
 * region_archive_io_stats() (region_archive.h); NOT a telemetry wire field.
 *
 * region_io_fopen/region_io_fread are drop-in wrappers around the libc
 * calls -- routing every region-file fopen/fread through them (instead of
 * calling fopen/fread directly) is what makes the counters exhaustive
 * rather than a hand-picked subset. */
/* MAPFILL S2 r3: one record served from memory to region_archive_read_chunk_nbt
 * (owner thread only; set and cleared around a single load). */
static struct {
	const uint8_t* record;
	size_t len;
	uint32_t path_hash;
	w_coord_t x, z;
	bool armed;
} s_served_record;
static uint32_t s_served_records;
/* WII1: region_io_wait calls taken while the held map's attempt runs
 * (region_archive_map_attempt): the number and the longest one. A nonzero
 * count names the SD-write wait the b6 Wii runs paid inside a map step. */
static bool s_map_attempt;
static uint32_t s_map_attempt_waits, s_map_attempt_wait_max_us;
static const char* s_map_attempt_wait_site; /* the public entry that waited */
static const char* s_io_wait_site_cur;
void region_archive_map_attempt(bool on) { s_map_attempt = on; }
const char* region_archive_map_attempt_wait_site(void) {
	return s_map_attempt_wait_site ? s_map_attempt_wait_site : "(none)";
}
void region_archive_map_attempt_waits(uint32_t* waits, uint32_t* max_us) {
	if(waits) *waits = s_map_attempt_waits;
	if(max_us) *max_us = s_map_attempt_wait_max_us;
}
static uint32_t s_region_fopen_count = 0;
static uint32_t s_region_fread_count = 0;
static uint64_t s_region_bytes_read = 0;
static uint32_t s_path_open_attempts, s_path_open_us, s_path_total_us;

void region_archive_path_profile_stats(uint32_t out[3]) {
	out[0] = __atomic_load_n(&s_path_open_attempts, __ATOMIC_RELAXED);
	out[1] = __atomic_load_n(&s_path_open_us, __ATOMIC_RELAXED);
	out[2] = __atomic_load_n(&s_path_total_us, __ATOMIC_RELAXED);
}

void region_archive_path_profile_note(uint32_t elapsed_us) {
	if(s_region_profile)
		__atomic_fetch_add(&s_path_total_us, elapsed_us, __ATOMIC_RELAXED);
}

void region_archive_path_profile_emit(const char* marker, uint32_t elapsed_us) {
#ifdef PLATFORM_WII
	if(!s_region_profile || !hw_telemetry_active()) return;
	int saved_errno = errno;
	uint32_t stats[3];
	region_archive_path_profile_stats(stats);
	unsigned cache[3]; save_path_stats(cache);
	hw_telemetry_save_path_note(marker, elapsed_us, stats, cache);
	errno = saved_errno;
#endif
}

static void region_path_profile_end(ptime_t start) {
#ifdef PLATFORM_WII
	if(!s_region_profile) return;
	int saved_errno = errno;
	region_archive_path_profile_note((uint32_t)(time_diff_s(start, time_get()) * 1e6f));
	errno = saved_errno;
#endif
}

/* C27 FILEBUF (D9 MEM1 diagnosis, cause 1). Without a buffer policy every
 * region/journal/temporary stream got its stdio buffer from newlib's
 * __smakebuf_r on the first I/O: _memalign_r(64, 32768), a 32,776-byte MEM1
 * chunk that lives exactly as long as the FILE. Region handles turn over all
 * through streaming, so those 32 KiB chunks landed at new addresses and pinned
 * holes in the newlib heap. Each stream opened here now gets one of these
 * process-lifetime, 64-byte-aligned 32 KiB buffers via setvbuf(_IOFBF) right
 * after fopen/fdopen, before any I/O. Same mode, size and alignment as newlib's
 * own; the bytes read and written are unchanged (regular files keep newlib's
 * __SNPT seek policy on both paths).
 *
 * OWNERSHIP IS KEYED BY SLOT (r2, R22). newlib's fclose makes the FILE*
 * reusable (__sfp) before it returns, and the I/O helper and the server
 * thread open/close streams without common exclusion, so a FILE* address can
 * belong to a NEW stream before the old stream's slot is released. Close
 * therefore DETACHES the slot's FILE* mapping under the pool lock BEFORE
 * fclose (no mapping to a soon-recyclable address survives), keeps the slot
 * claimed through fclose (which flushes through the buffer), and releases the
 * claim by slot index only after fclose returns. Every claim/attach/detach/
 * release runs under s_filebuf_lock; setvbuf and fclose run outside it.
 *
 * An empty pool never fails an open: the stream keeps stdio's default buffer
 * and the miss is counted (fallback). No handle cap is added.
 * REGION_FILEBUF_SLOTS (region_archive.h) is the measured simultaneous
 * high-water plus margin, see there.
 *
 * F2b (merge/SPLIT-MEMORY-REPORT-1202.md rank 2): the 20 x 32 KiB = 655,360 B
 * of slots are no longer a static MEM1 array (every static byte is a byte
 * Arena1 never has). They are ONE process-lifetime block that main's boot
 * takes from MEM2 right after mem2_init, before any thread, archive or
 * display list (region_archive_filebuf_storage_init; so it leaves no MEM2
 * hole), via mem2_alloc: 32-byte aligned from the carve, rounded up here to
 * the same 64-byte alignment the static array and newlib's own buffers had.
 * Same slots, size, mode and alignment, so the bytes read and written are
 * unchanged; only the address range moves. setvbuf buffers are only ever
 * memcpy'd by newlib/libfat (libogc's SD driver DMAs through its own
 * iosAlloc'ed bounce buffer, docs/wii_boot_death_gate.md), and MEM2 is
 * ordinary cached RAM to the CPU. If the carve cannot take it, mem2_alloc
 * falls back to the ordinary heap (MEM1) -- exactly today's cost and
 * behaviour, recorded as where=heap. Only if that fails too is the pool
 * empty: every open then keeps stdio's own buffer and is counted as a
 * fallback (the pre-C27 path; never an open failure). A process that never
 * ran main's boot (PC tests, tools) takes the block on the first open. */
#define REGION_FILEBUF_TOTAL ((size_t)REGION_FILEBUF_SLOTS * REGION_FILEBUF_BYTES)
static unsigned char* s_filebuf_base; /* 64-aligned, REGION_FILEBUF_TOTAL */
static struct region_filebuf_boot s_filebuf_boot;
#define FILEBUF_SLOT(k) (s_filebuf_base + (size_t)(k) * REGION_FILEBUF_BYTES)
#ifdef CAVEWII_REGION_ARCHIVE_TEST
static void* (*s_filebuf_test_alloc)(size_t);
static void (*s_filebuf_test_release)(void*);
static void* s_filebuf_raw; /* the allocation itself, for the test reset */
#endif

static void* region_filebuf_block_alloc(size_t bytes) {
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(s_filebuf_test_alloc)
		return s_filebuf_test_alloc(bytes);
#endif
	/* MEM2_T_REGION names the block in the carve owner rows */
	return mem2_alloc_tagged(bytes, MEM2_T_REGION);
}

/* One-time: boot (single-threaded) or the first open's one-time lock init
 * (region_filebuf_lock_ready, CAS-serialized). */
static __attribute__((noinline, optimize("Os"))) void
region_filebuf_storage_take(bool lazy) {
	if(s_filebuf_boot.where != REGION_FILEBUF_WHERE_NONE)
		return;
	struct region_filebuf_boot b = {.bytes = REGION_FILEBUF_TOTAL, .lazy = lazy};
#ifdef PLATFORM_WII
	size_t largest = 0;
	b.mem2_free_before = mem2_carve_free_bytes();
	b.mem2_largest_before = mem2_carve_largest_allocatable_bytes(&largest)
		? largest : SIZE_MAX;
#else
	b.mem2_free_before = b.mem2_largest_before = SIZE_MAX; /* no carve */
#endif
	void* raw = region_filebuf_block_alloc(REGION_FILEBUF_TOTAL + 64u);
	if(!raw) {
		b.where = REGION_FILEBUF_WHERE_UNAVAILABLE;
		b.mem2_largest_after = b.mem2_largest_before;
		s_filebuf_boot = b;
		return;
	}
	/* round up to 64 inside the +64 slack: mem2_alloc is 32-aligned on the Wii
	 * (carve or heap fallback), a PC heap may be 16-aligned (r1 test caught an
	 * address-dependent 16-byte overrun of the last slot with +32) */
	unsigned char* base = (unsigned char*)(((uintptr_t)raw + 63u) & ~(uintptr_t)63u);
	b.base = base;
	b.align = (uint32_t)((uintptr_t)base & 4095u);
#ifdef PLATFORM_WII
	b.where = (uintptr_t)base >= 0x90000000u ? REGION_FILEBUF_WHERE_MEM2
		: REGION_FILEBUF_WHERE_HEAP;
	largest = 0;
	b.mem2_largest_after = mem2_carve_largest_allocatable_bytes(&largest)
		? largest : SIZE_MAX;
	/* mem2_alloc's ordinary-heap fallback: MEM1, counted like today's
	 * static array never was (MEM1_REGION owner bytes, held for life) */
	if(b.where == REGION_FILEBUF_WHERE_HEAP)
		mem1_owner_hold(MEM1_REGION, raw, REGION_FILEBUF_TOTAL + 64u);
#else
	b.where = REGION_FILEBUF_WHERE_HEAP;
	b.mem2_largest_after = SIZE_MAX;
#endif
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	s_filebuf_raw = raw;
#endif
	s_filebuf_base = base;
	s_filebuf_boot = b;
}

void region_archive_filebuf_storage_init(void) {
	region_filebuf_storage_take(false);
}

__attribute__((noinline, optimize("Os")))
bool region_archive_filebuf_boot_info(struct region_filebuf_boot* out) {
	if(out)
		*out = s_filebuf_boot;
	return s_filebuf_boot.where != REGION_FILEBUF_WHERE_NONE;
}
/* Guarded by s_filebuf_lock. claim: slot leased (attach..after fclose);
 * file: the open stream using it, NULL while attaching or closing. */
static bool s_filebuf_claim[REGION_FILEBUF_SLOTS];
static FILE* s_filebuf_file[REGION_FILEBUF_SLOTS];
/* Written under the lock, read lock-free (atomic 4-byte) by telemetry. */
static uint32_t s_filebuf_hits, s_filebuf_fallback, s_filebuf_live,
	s_filebuf_peak;
/* One-time lock init without spinning (single-core Wii, no timeslicing):
 * 0 none, 1 initializing, 2 ready, 3 failed. A caller that finds it not ready
 * takes the counted default-buffer path instead of waiting. */
static struct thread_mutex s_filebuf_lock;
static uint32_t s_filebuf_lock_state;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
static bool s_filebuf_off; /* test-only: the "before" path, no setvbuf */
static void (*s_filebuf_after_fclose)(void); /* test-only interleaving hook */
#endif

static bool region_filebuf_lock_ready(void) {
	uint32_t st = __atomic_load_n(&s_filebuf_lock_state, __ATOMIC_ACQUIRE);
	if(st == 2u)
		return true;
	uint32_t expect = 0;
	if(st != 0u
	   || !__atomic_compare_exchange_n(&s_filebuf_lock_state, &expect, 1u,
			false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
		return false;
	bool ok = thread_mutex_init(&s_filebuf_lock);
	region_filebuf_storage_take(true); /* F2b: no-op after main's boot */
	__atomic_store_n(&s_filebuf_lock_state, ok ? 2u : 3u, __ATOMIC_RELEASE);
	return ok;
}

/* Lock held: a plain read-modify-write published as one 4-byte store. */
static void region_filebuf_count(uint32_t* counter, uint32_t value) {
	__atomic_store_n(counter, value, __ATOMIC_RELAXED);
}

static void region_filebuf_attach(FILE* f) {
	if(!f)
		return;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(__atomic_load_n(&s_filebuf_off, __ATOMIC_RELAXED))
		return;
#endif
	int saved_errno = errno;
	if(!region_filebuf_lock_ready()) {
		__atomic_fetch_add(&s_filebuf_fallback, 1u, __ATOMIC_RELAXED);
		errno = saved_errno;
		return;
	}
	int k = -1;
	thread_mutex_lock(&s_filebuf_lock);
	for(uint32_t i = 0; s_filebuf_base && i < REGION_FILEBUF_SLOTS; i++)
		if(!s_filebuf_claim[i]) {
			s_filebuf_claim[i] = true; /* leased; not yet mapped to f */
			s_filebuf_file[i] = NULL;
			k = (int)i;
			break;
		}
	if(k < 0)
		region_filebuf_count(&s_filebuf_fallback, s_filebuf_fallback + 1u);
	thread_mutex_unlock(&s_filebuf_lock);
	if(k < 0) {
		errno = saved_errno;
		return;
	}
	bool ok = setvbuf(f, (char*)FILEBUF_SLOT(k), _IOFBF, REGION_FILEBUF_BYTES)
		== 0;
	thread_mutex_lock(&s_filebuf_lock);
	if(ok) {
		s_filebuf_file[k] = f;
		region_filebuf_count(&s_filebuf_hits, s_filebuf_hits + 1u);
		region_filebuf_count(&s_filebuf_live, s_filebuf_live + 1u);
		if(s_filebuf_live > s_filebuf_peak)
			region_filebuf_count(&s_filebuf_peak, s_filebuf_live);
	} else {
		/* Refused: the stream keeps its own buffer policy, untouched. */
		s_filebuf_claim[k] = false;
		region_filebuf_count(&s_filebuf_fallback, s_filebuf_fallback + 1u);
	}
	thread_mutex_unlock(&s_filebuf_lock);
	errno = saved_errno;
}

/* BEFORE fclose: unmap `f` from its slot and return the slot, still claimed,
 * or -1 (fallback stream). After this no slot names the FILE* address. */
static int region_filebuf_detach(FILE* f) {
	if(!f || __atomic_load_n(&s_filebuf_lock_state, __ATOMIC_ACQUIRE) != 2u)
		return -1;
	int k = -1;
	thread_mutex_lock(&s_filebuf_lock);
	for(uint32_t i = 0; i < REGION_FILEBUF_SLOTS; i++)
		if(s_filebuf_claim[i] && s_filebuf_file[i] == f) {
			s_filebuf_file[i] = NULL;
			k = (int)i;
			break;
		}
	thread_mutex_unlock(&s_filebuf_lock);
	return k;
}

/* AFTER fclose returned: the slot's buffer is no longer used by anyone. */
static void region_filebuf_release(int k) {
	if(k < 0)
		return;
	thread_mutex_lock(&s_filebuf_lock);
	assert(s_filebuf_claim[k] && !s_filebuf_file[k] && s_filebuf_live > 0);
	s_filebuf_claim[k] = false;
	region_filebuf_count(&s_filebuf_live, s_filebuf_live - 1u);
	thread_mutex_unlock(&s_filebuf_lock);
}

void region_archive_filebuf_counters(uint32_t out[REGION_FILEBUF_COUNTERS]) {
	out[0] = __atomic_load_n(&s_filebuf_hits, __ATOMIC_RELAXED);
	out[1] = __atomic_load_n(&s_filebuf_fallback, __ATOMIC_RELAXED);
	out[2] = __atomic_load_n(&s_filebuf_live, __ATOMIC_RELAXED);
	out[3] = __atomic_load_n(&s_filebuf_peak, __ATOMIC_RELAXED);
	out[4] = REGION_FILEBUF_SLOTS;
}

/* Handle census only; the third counter is zero, not libc allocated bytes. */
static FILE* region_churn_fopen(const char* path, const char* mode) {
    FILE* file = fopen(path, mode);
    region_filebuf_attach(file); /* before the first I/O */
    mem1_churn_diag_acquire(MEM1_CHURN_REGION_FILE, file, 0);
    return file;
}
/* Unbuffered read-only stream for rio_record_file: never leases one of the 20
 * MEM2 REGION_FILEBUF_SLOTS and calls setvbuf() at most once (no C99 UB). */
static FILE* region_churn_fopen_unbuffered(const char* path, const char* mode) {
    FILE* file = fopen(path, mode);
    if(file)
        (void)setvbuf(file, NULL, _IONBF, 0);
    mem1_churn_diag_acquire(MEM1_CHURN_REGION_FILE, file, 0);
    return file;
}
static int region_churn_fclose(FILE* file) {
    /* fclose consumes the handle even when its flush reports failure. */
    int slot = region_filebuf_detach(file); /* unmapped, still claimed */
    mem1_churn_diag_release(MEM1_CHURN_REGION_FILE, file);
    int rc = fclose(file);
#ifdef CAVEWII_REGION_ARCHIVE_TEST
    if(s_filebuf_after_fclose) {
        int saved_errno = errno;
        s_filebuf_after_fclose(); /* the FILE* may be recycled right here */
        errno = saved_errno;
    }
#endif
    region_filebuf_release(slot); /* the FILE no longer exists */
    return rc;
}

#ifdef CAVEWII_REGION_ARCHIVE_TEST
void region_archive_test_filebuf_enable(bool on) {
	__atomic_store_n(&s_filebuf_off, !on, __ATOMIC_RELAXED);
}
FILE* region_archive_test_filebuf_fopen(const char* path, const char* mode) {
	return region_churn_fopen(path, mode);
}
int region_archive_test_filebuf_fclose(FILE* f) {
	return region_churn_fclose(f);
}
const void* region_archive_test_filebuf_of(FILE* f) {
	if(!f || !region_filebuf_lock_ready())
		return NULL;
	const void* b = NULL;
	thread_mutex_lock(&s_filebuf_lock);
	for(uint32_t i = 0; i < REGION_FILEBUF_SLOTS; i++)
		if(s_filebuf_claim[i] && s_filebuf_file[i] == f)
			b = FILEBUF_SLOT(i);
	thread_mutex_unlock(&s_filebuf_lock);
	return b;
}
uint32_t region_archive_test_filebuf_claimed(void) {
	uint32_t n = 0;
	if(!region_filebuf_lock_ready())
		return 0;
	thread_mutex_lock(&s_filebuf_lock);
	for(uint32_t i = 0; i < REGION_FILEBUF_SLOTS; i++)
		n += s_filebuf_claim[i] ? 1u : 0u;
	thread_mutex_unlock(&s_filebuf_lock);
	return n;
}
/* F2b: drop the block (nothing may be leased) and take it again now through
 * `alloc` (NULL = the production allocator). The old block is freed through
 * the release that matches the allocator that made it (mem2_free for the
 * production one; a test allocator's block through its `release`, NULL =
 * that test block is left to the process). */
void region_archive_test_filebuf_storage_reset(void* (*alloc)(size_t),
	void (*release)(void*)) {
	if(!region_filebuf_lock_ready())
		return;
	thread_mutex_lock(&s_filebuf_lock);
	for(uint32_t i = 0; i < REGION_FILEBUF_SLOTS; i++)
		assert(!s_filebuf_claim[i]);
	void* old = s_filebuf_raw;
	void (*old_release)(void*) = s_filebuf_test_alloc ? s_filebuf_test_release
		: mem2_free;
	s_filebuf_base = NULL;
	s_filebuf_raw = NULL;
	s_filebuf_boot = (struct region_filebuf_boot){0};
	thread_mutex_unlock(&s_filebuf_lock);
	if(old && old_release)
		old_release(old);
	s_filebuf_test_alloc = alloc;
	s_filebuf_test_release = release;
	region_filebuf_storage_take(true);
}
void region_archive_test_filebuf_after_fclose(void (*hook)(void)) {
	s_filebuf_after_fclose = hook;
}
void region_archive_test_filebuf_reset_stats(void) {
	if(!region_filebuf_lock_ready())
		return;
	thread_mutex_lock(&s_filebuf_lock);
	s_filebuf_hits = s_filebuf_fallback = 0;
	s_filebuf_peak = s_filebuf_live;
	thread_mutex_unlock(&s_filebuf_lock);
}
#endif

/* Timing is armed by the existing developer work-profile before threads
 * start. Journal opens were outside the legacy region-only census. */
static FILE* region_path_fopen(const char* path, const char* mode) {
#ifdef PLATFORM_WII
	ptime_t start = region_work_start();
#endif
	FILE* f = region_churn_fopen(path, mode);
	int saved_errno = errno;
	if(s_region_profile) {
		__atomic_fetch_add(&s_path_open_attempts, 1u, __ATOMIC_RELAXED);
#ifdef PLATFORM_WII
		__atomic_fetch_add(&s_path_open_us,
			(uint32_t)(time_diff_s(start, time_get()) * 1e6f), __ATOMIC_RELAXED);
#endif
	}
	errno = saved_errno;
	return f;
}

static FILE* region_io_fopen(const char* path, const char* mode) {
	FILE* f = region_path_fopen(path, mode);
	if(f)
		s_region_fopen_count++;
	return f;
}

/* Counts the CALL (one syscall-ish stdio operation) and accumulates the
 * bytes ACTUALLY read -- a short/partial read (the validated partial-tail
 * case, see region_read_record) contributes only what it really returned,
 * not the requested size, so bytes_read stays an honest "bytes off the
 * card" number rather than a request-size upper bound. */
static size_t region_io_fread(void* ptr, size_t size, size_t nmemb, FILE* f) {
	size_t got = fread(ptr, size, nmemb, f);
	s_region_fread_count++;
	s_region_bytes_read += (uint64_t)got * (uint64_t)size;
	return got;
}

void region_archive_io_stats(uint32_t* fopen_n, uint32_t* fread_n,
							 uint64_t* bytes_read) {
	if(fopen_n)
		*fopen_n = s_region_fopen_count;
	if(fread_n)
		*fread_n = s_region_fread_count;
	if(bytes_read)
		*bytes_read = s_region_bytes_read;
}

#ifdef CAVEWII_REGION_ARCHIVE_TEST
void region_archive_io_stats_reset(void) {
	s_region_fopen_count = 0;
	s_region_fread_count = 0;
	s_region_bytes_read = 0;
}
#endif

static uint32_t conv_u32_native(uint8_t* data) {
	// Shift in UNSIGNED: data[i] promotes to (signed) int, so `data[0] << 24` for
	// data[0] >= 0x80 overflows INT_MAX = signed-integer-overflow UB (a UBSan abort
	// when loading a foreign/corrupt .mcr whose offset/length high byte is set). The
	// uint32_t casts are bit-identical on every target and remove the UB.
	return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16)
		| ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

static void conv_native_u32(uint32_t in, uint8_t* data) {
	data[0] = in >> 24;
	data[1] = (in >> 16) & 0xFF;
	data[2] = (in >> 8) & 0xFF;
	data[3] = in & 0xFF;
}

static size_t fread_u32(uint32_t* out, FILE* f) {
	size_t res = region_io_fread(out, sizeof(uint32_t), 1, f);
	if(res == 1)
		*out = conv_u32_native((uint8_t*)out);
	return res;
}

static size_t fwrite_u32(uint32_t in, FILE* f) {
	uint8_t tmp[sizeof(uint32_t)];
	conv_native_u32(in, tmp);

	return fwrite(tmp, sizeof(uint32_t), 1, f);
}

/* Epoch-seconds stamp for the McRegion per-chunk timestamp table (sector 1,
 * file bytes 4096..8191, one big-endian u32 per chunk slot). Beta stamps every
 * chunk write: RegionFile.write ends with func_22208_b(x, z,
 * (int)(System.currentTimeMillis() / 1000L)), which seeks 4096+(x+z*32)*4 and
 * writeInt()s [decompile 740c583 RegionFile.java write:232, func_22208_b:265-
 * 269]. time(NULL) is that same Unix epoch on both targets -- the Wii's libogc
 * seeds the timebase from the RTC at boot and its gettod adds the 1970->2000
 * bias 946684800 (see the UPTIME BASE note in platform/watchdog.c) -- and the
 * truncating u32 cast is bit-identical to Beta's (int) cast. A host whose
 * clock is unavailable (time() failing, or a pre-1970 reading) stamps the
 * placeholder 1: "written, date unknown" must stay distinguishable from the
 * table's never-written 0 -- the all-zero table is exactly what cost the
 * 2026-08-07 save forensics its per-chunk dating
 * (docs/save_forensics_2026-08-07.md). */
/* G9 R19 test seams (region_archive.h). Compiled only into the test pools;
 * inert until a test arms them. */
#ifdef CAVEWII_REGION_ARCHIVE_TEST
static uint32_t s_test_clock;
static bool s_test_encode_reference;
static region_trace_hook s_test_trace;
static void (*s_test_payload_hook)(void);
void region_archive_test_payload_hook(void (*hook)(void)) {
	__atomic_store_n(&s_test_payload_hook, hook, __ATOMIC_RELEASE);
}
void region_archive_test_clock(uint32_t stamp) { s_test_clock = stamp; }
void region_archive_test_encode_reference(bool on) { s_test_encode_reference = on; }
void region_archive_test_trace(region_trace_hook hook) {
	__atomic_store_n(&s_test_trace, hook, __ATOMIC_RELEASE);
}
void region_archive_test_trace_note(int op, const char* path, uint64_t a,
									uint64_t b) {
	region_trace_hook hook = __atomic_load_n(&s_test_trace, __ATOMIC_ACQUIRE);
	if(hook)
		hook(op, path, a, b);
}
static bool region_trace_armed(void) {
	return __atomic_load_n(&s_test_trace, __ATOMIC_ACQUIRE) != NULL;
}
#define REGION_TRACE(op, ra, a, b)                                           \
	region_archive_test_trace_note((op), string_get_cstr((ra)->file_name),   \
								   (uint64_t)(a), (uint64_t)(b))
#else
#define REGION_TRACE(op, ra, a, b) ((void)0)
#endif

static uint32_t region_timestamp_now(void) {
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(s_test_clock)
		return s_test_clock & ~UINT32_C(0x80000000);
#endif
	time_t now = time(NULL);
	if(now == (time_t)-1 || now <= 0)
		return 1;
	/* Mask the canonical flag bit off the SECONDS value so the stamp itself
	 * stays Beta-exact and bit 31 only ever carries the flag. */
	return (uint32_t)now & ~UINT32_C(0x80000000);
}

/* --- THE CANONICAL RECORD FLAG (round 4, 2026-09-08) ----------------------
 * region_archive_set_chunk used to READ THE STORED RECORD BACK on every save
 * of an existing chunk -- an SD read plus a zlib inflate plus a full NBT parse
 * of ~80 KB -- purely so the lossless-preservation merge could keep anything
 * foreign the in-memory chunk cannot express. The pre-regression baseline
 * (dab600e9) did no read-back at all, and on the real Wii that read costs far
 * more than the 96-97 us it measures on PC.
 *
 * WHAT THE FLAG MEANS. A slot is flagged CANONICAL when the record on disk is
 * a plain dump of the `root` tree region_archive_set_chunk builds from
 * scratch -- no `original` merged into it -- whose TileEntities list is EMPTY,
 * whose Entities list is EMPTY and whose CaveWiiTileEntitiesComplete byte is 1.
 *
 * WHY THAT MAKES THE READ-BACK SKIPPABLE, byte for byte. With such a record as
 * `original`, the merge produces exactly the fresh dump:
 *   - the .Level tag SET and ORDER are the ones level_list_nodes emits, and
 *     item_nbt_replace replaces in place, so no tag moves;
 *   - Blocks / Data / SkyLight / BlockLight / HeightMap / xPos / zPos /
 *     TerrainPopulated are replaced by nbt_clone of the fresh node;
 *   - LastUpdate (save-enc-1030): with a known world time the merge replaces
 *     it with the same stamp the fresh path writes; without one the merge
 *     keeps it from `original`, where the fresh path wrote 0 -- the same 0
 *     the fresh path writes again. (A stamp-only difference is treated as a
 *     no-op by the whole-record compare; that compare is the one behaviour
 *     the short-circuit already does not reproduce, see below);
 *   - CaveWiiTileEntitiesComplete is likewise kept from `original`, which is
 *     why the flag requires it to be 1 AND the fast path requires the write it
 *     is about to perform to produce 1 as well;
 *   - TileEntities/Entities go through tile_entities_preserve /
 *     chunk_entities_preserve with native == true (the marker tag is present)
 *     over an EMPTY original list, whose per-row completeness loop is
 *     vacuously complete, so both return nbt_clone(generated) -- except that
 *     (save-enc-1030) an empty list that stays empty is kept verbatim, so a
 *     canonical record written BEFORE save-enc-1030 (empty lists typed 10)
 *     keeps 10 through the merge while this short-circuit rewrites it with
 *     the Beta type 1. That is the one byte pair where the two paths differ,
 *     only for records older than this encoding; both are valid NBT;
 *   - there is nothing else in the record: no foreign tag, no TAG_RAW_COMPOUND
 *     and no retained item image, so item_nbt_has_retained is false by
 *     construction on a tree every node of which was just built here.
 * test_region_index_journal_equiv check_canonical_* proves this by running
 * both paths over the same saves and memcmp-ing the stored records.
 *
 * WHERE IT LIVES. Bit 31 of the per-chunk entry in the McRegion timestamp
 * table (header sector 1, file bytes 4096..8191). There is no spare bit in the
 * OFFSET table -- its 32 bits are 24 sector offset + 8 sector count, and
 * stealing an offset bit would make the file unreadable to Beta. The timestamp
 * is epoch seconds stored as a SIGNED int (Beta writes
 * (int)(System.currentTimeMillis()/1000L)), so bit 31 is unused until
 * 2038-01-19 -- NOT 2106; the field is signed, and after 2038 the seconds
 * themselves need that bit. Every property this flag needs falls out of that
 * placement:
 *   - a world written by Beta, by an older CaveWii build, or by any external
 *     tool has bit 31 CLEAR -> unknown -> the read-back happens, so old worlds
 *     stay correct with no format version to negotiate;
 *   - any external write to a chunk RESTAMPS its timestamp (Beta RegionFile
 *     write always does), which clears the bit and self-invalidates the flag;
 *   - it rides the stamp this layer already performs per published chunk, so
 *     it costs no extra write, no extra fsync, no directory transaction.
 * DEVIATION, stated on purpose: our timestamps carry a set high bit, so a
 * reader that interprets them as a signed epoch sees a negative date. Beta
 * 1.7.3 writes that table and never reads it, and nothing in this port reads
 * it either (chunkTimestamps is a private int[1024] that RegionFile fills at
 * open and never reads: decompile net/minecraft/src/RegionFile.java:28, :76-78,
 * :210, :243-247); region_timestamp_now masks the bit off so the seconds value
 * itself stays Beta-exact. Documented in docs/deviations.md, "Bit 31 of the
 * per-chunk TIMESTAMP entry carries a CANONICAL-RECORD flag".
 *
 * THE CANONICAL FLAG'S DURABILITY (round-4 fix round 2, 2026-09-08).
 * Ordering alone is not enough, because every one of these flag writes is a
 * four-byte write into a 512-byte device sector shared by 128 chunk slots: a
 * power cut during its read-modify-write can leave that sector TORN, and a
 * tear that leaves bit 31 readable as set -- on the written slot OR on a
 * NEIGHBOUR slot whose record really does hold foreign NBT -- is silent data
 * loss, because that slot's next save then skips the read-back. Round 4's
 * first cut journalled only the pessimistic CLEAR and left the per-write stamp
 * and the SET as plain unjournalled sector writes, so the tear was still
 * reachable. It no longer is:
 *
 *   THE INVARIANT: every write this layer makes to a timestamp sector -- the
 *   per-chunk stamp, the canonical SET and the canonical CLEAR alike -- is
 *   carried, before-image and after-image, inside the SAME crc'd journal
 *   record as the offset sectors of that publication and is durable before any
 *   of those sectors flips, so replay leaves each slot either wholly in its old
 *   state (old offset entry, old flag) or wholly in its new one (new offset
 *   entry, new flag), and no torn timestamp sector -- on the slot written or on
 *   any of its 127 neighbours -- can leave bit 31 readable as set over a record
 *   this layer did not write.
 *
 * The SET therefore no longer has to wait until after region_index_retire: with
 * the offset entry and the stamp in one record, there is no window in which the
 * flag can be durable ahead of the record it describes. Three properties make
 * that hold:
 *
 *   (a) ONE RECORD, both sectors. region_pending_sectors pulls the timestamp
 *       sector of EVERY delta in the batch in beside its offset sector, and
 *       region_publish_journal makes the whole record durable before
 *       region_publish_sectors flips the first of them. There is no stamp write
 *       outside a record any more -- so a torn timestamp sector always has a
 *       crc'd image to be repaired from, whichever slot the tear damaged.
 *   (b) A TIMESTAMP SECTOR IS ALL-OR-NOTHING ON REPLAY. An offset sector is
 *       self-contained -- either image names a fully durable payload -- which is
 *       why region_journal_apply resolves offset sectors per sector and may
 *       land a multi-sector record partly committed (round 2's documented
 *       property, unchanged). A FLAG is not self-contained: its truth depends
 *       on which record the offset entry names. So a timestamp sector's
 *       after-image is kept only when EVERY entry of the record was found
 *       committed; if any entry was not, every timestamp sector in the record
 *       is restored to its before-image. That removes the one dangerous mix --
 *       a set bit over a still-old offset entry.
 *   (c) THE BEFORE-IMAGE IS THE SAFE IMAGE, not merely the old bytes. For a
 *       slot whose incoming record is NOT canonical, region_sector_images
 *       clears bit 31 in the before-image as well as the after-image, so the
 *       restored sector can never re-assert a flag over a record that is about
 *       to be, or already is, replaced by a non-canonical one. Every other slot
 *       -- in particular every neighbour the batch does not touch -- keeps its
 *       live bytes verbatim in both images, so it is repaired to exactly what
 *       it said before the publication.
 *
 * By crash point, for any slot in the batch:
 *   - before the journal record is durable: nothing on disk has moved (every
 *     sector write comes after the journal barrier), so the old record and the
 *     old flag are both live and consistent;
 *   - record durable, sectors partly or wholly unflipped: replay restores every
 *     timestamp sector to its before-image, i.e. to the old flag with any
 *     needed clear already applied, over whichever offset entries survived --
 *     the worst outcome is a lost optimization, i.e. a read-back;
 *   - record durable, every sector flipped (with or without the retire): replay
 *     is a no-op and the new flag describes the new record;
 *   - torn timestamp sector, anywhere in the record: it matches neither image,
 *     so the record is not fully committed and (b) restores it.
 * Doubt always resolves towards reading.
 *
 * COST: the timestamp sectors of the batch join the record (one 1,028-byte
 * entry and one 512-byte sector write per DISTINCT timestamp sector, at most
 * REGION_INDEX_SECTORS of them however many chunks the batch holds), and the
 * per-chunk stamp writes this layer used to issue one at a time disappear into
 * them. The fsync count per publication is unchanged at three. */
#define REGION_CANON_BIT UINT32_C(0x80000000)
_Static_assert(REGION_CANON_WORDS * 32 == REGION_SIZE * REGION_SIZE,
			   "the canon bitmap must cover exactly one bit per chunk slot");

static bool region_canon_get(const struct region_archive* ra, size_t index) {
	assert(index < REGION_SIZE * REGION_SIZE);
	return (ra->canon[index / 32] >> (index % 32)) & 1u;
}

/* An open batch's newest offset names its pending record, not the record
 * described by the last published timestamp bitmap. The sole-writer trust
 * gate remains at the call site. */
/* G9 R19 (deferred IO): an un-retired publication of the slot is newer
 * than the bitmap; defined with the deferred-IO server side. */
static bool rio_canon_inflight(const struct region_archive* ra, size_t index,
							   bool* canonical);
static bool region_canon_latest(const struct region_archive* ra, size_t index) {
	for(size_t k = 0; k < ra->pending_count; k++)
		if(ra->pending_index[k] == (uint16_t)index)
			return ra->pending_canon[k];
	bool inflight;
	if(rio_canon_inflight(ra, index, &inflight))
		return inflight;
	return region_canon_get(ra, index);
}

static void region_canon_set(struct region_archive* ra, size_t index,
							 bool value) {
	assert(index < REGION_SIZE * REGION_SIZE);
	uint32_t mask = UINT32_C(1) << (index % 32);
	if(value)
		ra->canon[index / 32] |= mask;
	else
		ra->canon[index / 32] &= ~mask;
}

/* Load the bitmap from header sector 1 at open. A short or absent timestamp
 * table (a freshly created region, a truncated file) simply leaves every bit
 * clear, which is the conservative answer.
 *
 * Read one 512-byte header sector at a time into an automatic buffer (round-4
 * fix round, item 4). The first cut used a 4 KB FUNCTION-STATIC table, which
 * was both non-reentrant -- two region handles opening at once would have
 * shared it -- and 4 KB of permanent .bss for a buffer live only during an
 * open. The bound is stated and enforced: REGION_SECTOR_SIZE bytes of stack,
 * eight iterations, on a path that is not recursive and not on the tick
 * stack.
 *
 * MEASURED MEM1 delta (powerpc-eabi-gcc -O3 -DNDEBUG -DPLATFORM_WII, `size`
 * on region_archive.o): the module's .bss is 258 bytes with this change,
 * against 4,225 without it -- **-3,967 bytes**, i.e. the 4,096-byte table
 * removed, minus the 129 bytes the second-handle guard's open-region table
 * adds back (`s_open_regions` 128 + the overflow flag). The transient cost is
 * +512 bytes of stack while an archive opens, and struct region_archive grows
 * 12 bytes (`publish_stamp` + `canon_gen` + `canon_open_slot`; fix round 2
 * retired the 32-byte `pending_clear[]`, since EVERY delta's timestamp sector
 * now joins the record), i.e. at most 48 bytes per resident world at
 * MAX_REGIONS 4. */
static void region_canon_load(struct region_archive* ra) {
	memset(ra->canon, 0, sizeof(ra->canon));
	uint8_t table[512]; /* one 512-byte HEADER sector; see REGION_INDEX_SECTOR */
	_Static_assert((REGION_SIZE * REGION_SIZE * 4) % sizeof(table) == 0,
				   "the timestamp table must be a whole number of sectors");
	if(fseek(ra->file, REGION_SECTOR_SIZE, SEEK_SET)) {
		clearerr(ra->file);
		return;
	}
	for(size_t s = 0; s < REGION_SIZE * REGION_SIZE * 4 / sizeof(table); s++) {
		if(region_io_fread(table, sizeof(table), 1, ra->file) != 1) {
			clearerr(ra->file);
			return;
		}
		for(size_t k = 0; k < sizeof(table) / 4; k++)
			if(conv_u32_native(table + k * 4) & REGION_CANON_BIT)
				region_canon_set(ra, s * (sizeof(table) / 4) + k, true);
	}
}

/* --- THE SECOND-HANDLE GUARD (round-4 fix round, item 5) ------------------
 * `ra->canon` is a cache of on-disk state and is only truthful while this
 * handle is the sole open handle on its region file. death_drop_recovery.c
 * opens its own handle on a region the world LRU may already hold; the records
 * it writes are never canonical, so they CLEAR bits on disk that the cached
 * handle would go on trusting -- and the cached handle would then skip the
 * read-back over the very entities the recovery just restored.
 *
 * The guard is a module-global table of the region paths that currently have an
 * open handle, plus a generation counter. A second open of a path already in
 * the table bumps the generation, which disarms EVERY handle whose stored
 * generation is older (the ones that may now be stale) as well as the new one
 * (whose bitmap the other handle may invalidate later). Handles are never
 * re-armed: a lost optimization is always the right side of this trade.
 *
 * Paths are compared by a 32-bit FNV-1a hash, so a collision can only cause a
 * FALSE conflict -- again the safe direction -- and a full table sets the
 * sticky overflow flag, which disarms everything for the rest of the process.
 * Pointers are deliberately not stored: a region_archive lives in the caller's
 * array and this table must never be able to dangle. */
#define REGION_OPEN_TABLE_MAX 16
static struct {
	uint32_t hash;
	uint16_t count;
} s_open_regions[REGION_OPEN_TABLE_MAX];
static bool s_open_regions_overflow;
static uint32_t s_canon_conflict_gen = 1;

static uint32_t region_path_hash(const char* path) {
	uint32_t h = UINT32_C(2166136261);
	for(; *path; path++) {
		h ^= (uint8_t)*path;
		h *= UINT32_C(16777619);
	}
	return h;
}

/* Register this handle's path. Returns the generation it may trust; SIZE_MAX
 * comes back in *slot when the table could not hold it. */
static uint32_t region_open_register(const char* path, size_t* slot) {
	uint32_t hash = region_path_hash(path);
	size_t free_slot = SIZE_MAX;
	*slot = SIZE_MAX;
	for(size_t k = 0; k < REGION_OPEN_TABLE_MAX; k++) {
		if(s_open_regions[k].count && s_open_regions[k].hash == hash) {
			s_open_regions[k].count++;
			*slot = k;
			/* CONFLICT. Bumping the generation disarms every handle that was
			 * already open (their stored generation can no longer match), and
			 * generation 0 -- which the counter never takes, it starts at 1 and
			 * only rises -- disarms THIS one permanently. A sentinel rather
			 * than "one past the counter", so a later conflict can never bump
			 * the counter INTO a disarmed handle's stored value and silently
			 * re-arm it. */
			if(s_canon_conflict_gen == UINT32_MAX)
				s_open_regions_overflow = true; /* cannot advance; disarm all */
			else
				s_canon_conflict_gen++;
			return 0;
		}
		if(!s_open_regions[k].count && free_slot == SIZE_MAX)
			free_slot = k;
	}
	if(free_slot == SIZE_MAX) {
		s_open_regions_overflow = true;
		return 0;
	}
	s_open_regions[free_slot].hash = hash;
	s_open_regions[free_slot].count = 1;
	*slot = free_slot;
	return s_canon_conflict_gen;
}

static void region_open_unregister(size_t slot) {
	if(slot < REGION_OPEN_TABLE_MAX && s_open_regions[slot].count)
		s_open_regions[slot].count--;
}

/* The fast path is armed only for a handle that has been alone on its file
 * since it loaded the bitmap. */
static bool region_canon_trusted(const struct region_archive* ra) {
	return !s_open_regions_overflow && ra->canon_gen != 0
		&& ra->canon_gen == s_canon_conflict_gen;
}

static int sort_region_chunks(const void* a, const void* b) {
	uint32_t offset_a = (*(const uint32_t*)a) >> 8;
	uint32_t offset_b = (*(const uint32_t*)b) >> 8;
	return (offset_a > offset_b) - (offset_a < offset_b);
}

static bool region_file_sector_count(FILE* f, uint32_t* sectors,
									 unsigned long* file_bytes) {
	assert(f && sectors && file_bytes);

	if(fseek(f, 0, SEEK_END) != 0)
		return false;

	long bytes = ftell(f);
	if(bytes < (long)(2 * REGION_SECTOR_SIZE))
		return false;

	/* Beta RegionFile extends a partial tail before constructing its sector map
	 * [740c583 RegionFile.java:48-54]. Count that physical tail sector here too:
	 * an indexed record can be complete even when only its zero padding was torn.
	 * Whether the declared record itself fits is checked per entry below. */
	unsigned long complete
		= (unsigned long)bytes / (unsigned long)REGION_SECTOR_SIZE;
	if(((unsigned long)bytes % (unsigned long)REGION_SECTOR_SIZE) != 0) {
		if(complete == UINT32_MAX)
			return false;
		complete++;
	}
	if(complete > UINT32_MAX)
		return false;
	*sectors = (uint32_t)complete;
	*file_bytes = (unsigned long)bytes;
	return true;
}

static bool file_overwrite_index(FILE* f, size_t index, uint32_t data);
static bool region_archive_flush(FILE* f);
/* Defined next to the commit path (it needs the test fail-injection hook and
 * region_archive_flush), but reachable from create/sync/destroy above it.
 * `site` is a region_publish_site; `charge` opens a REGION_COMMIT window (see
 * the enum comment for why the in-set_chunk sites must not). */
static bool region_publish_pending_at(struct region_archive* ra, int site,
									  bool charge);
static bool region_archive_publish_pending(struct region_archive* ra,
										   bool check_undo);
static bool region_publish_pending_async(struct region_archive* ra);
/* S1 completion-ring helpers; defined with region_archive_save_state below. */
static int region_job_reserve(struct region_archive* ra);
static void region_job_complete(struct region_archive* ra, int slot, bool ok);


/* --- ROUND 5: THE REGION I/O HELPER THREAD ---------------------------------
 * Everything above this comment runs on the server thread. The three fsyncs a
 * publication issues (payload barrier, journal record, header sectors) are
 * what blocked it for up to 984 ms in one tick on the real Wii far_walk, so
 * region_archive_batch_end no longer performs the publication: it REQUESTS one
 * and returns, and this thread performs it.
 *
 * WHAT MOVES: region_archive_publish_pending, unchanged, byte for byte. Sector
 * allocation, the payload write and the in-memory index update stay on the
 * server thread, which is why NO RECORD IS COPIED -- by the time a batch is
 * queued its payload bytes are already in the file and ra->offsets already
 * names them, so a read of an in-flight chunk takes the ordinary read path and
 * gets the NEW record. The extra memory cost of this design is the helper's
 * stack and nothing else. See tmp/round5_design.md.
 *
 * MUTUAL EXCLUSION is a per-HANDLE hand-off, not a lock: a handle is either
 * IDLE (server thread may touch it), QUEUED or RUNNING (the helper owns it).
 * Every public entry point calls region_io_drain first, which waits for IDLE.
 * With one helper and one server thread that is exactly a per-handle mutex,
 * and it cannot invert with the queue lock because the server never holds a
 * handle across a queue-lock acquisition. Accesses to OTHER handles are
 * unaffected -- which is the whole win, since the walk's loads-ahead and
 * evicts-behind are frequently in different region files.
 *
 * QUEUE BOUND: one outstanding request per handle, so the ring can hold every
 * open handle (REGION_OPEN_TABLE_MAX) and can never overflow -- there is no
 * "queue full, the server blocks" case. The bound that CAN bite is the
 * pre-existing REGION_BATCH_MAX (32 deltas): a batch that reaches it publishes
 * synchronously on the server thread, counted in journal-stats slot 9.
 *
 * A SECOND HANDLE on the same path (death_drop_recovery) is handled the way
 * the canonical bitmap already handles it: region_archive_create drains every
 * in-flight publication whose path hash matches before it registers, and a
 * handle that is not region_canon_trusted never arms the async path at all. */
enum region_io_state { RIO_IDLE = 0, RIO_QUEUED, RIO_RUNNING };

#define RJ_IO_BUSY_US 19
#define RJ_IO_MAX_US 20
#define RJ_IO_ASYNC 21
#define RJ_IO_WAITS 22
/* Round-5 fix round (M2): publications the bounded quiesce had to ABANDON --
 * the helper was still inside IOS when the deadline expired, so it was left
 * parked rather than joined forever. Non-zero means an abnormal exit walked
 * away from an in-flight publication; see region_archive_io_quiesce. */
#define RJ_IO_ABANDONED 23
/* Slots 24-31 (2026-09-11, split-screen save-path attribution). The server-
 * thread COMMIT slot (world_us[12]) is ONE number for three different things
 * -- the payload fwrite + stdio flush, the publications that ran INLINE
 * because they never reached the helper, and the header-read / allocator
 * bookkeeping around them -- and the helper's own busy time (19) says nothing
 * about how long the SERVER stood waiting for it. These split them so the
 * "move deflate off the server thread" decision rests on measured parts, not
 * on the one lump. Microsecond slots are Wii-only, exactly like 19/20. */
#define RJ_COMMIT_WRITE_US 24 /* payload fwrite + flush, server thread */
#define RJ_INLINE_PUB_US 25   /* publications run ON the server thread */
#define RJ_IO_WAIT_US 26      /* server thread blocked on the helper */
#define RJ_INDEX_READ_US 27   /* RETIRED: the per-write on-disk index read
									 * it timed was deleted (stg41: 57 ms/s
									 * for an unused value); stays 0 */
#define RJ_INLINE_PUBS 28     /* count of inline publications (portable) */
#define RJ_REBUILD_US 29      /* sector count + occupied-list rebuild/write */
static void region_journal_note_us(int slot, ptime_t start) {
#ifdef PLATFORM_WII
	if(s_region_profile)
		journal_stat(slot, (uint32_t)(time_diff_s(start, time_get()) * 1e6f));
#else
	(void)slot;
	(void)start;
#endif
}

/* 250 ms, the SAME budget hw_telemetry_shutdown spends on its sender
 * (CW_TEL_STOP_MS, source/platform/hw_tel_stop.h). Both are "one bounded
 * opportunity for a worker blocked in IOS to come back before the process
 * walks away"; there is no reason for the region helper's number to differ
 * from the one that was already chosen for exactly that question. */
#define REGION_IO_QUIESCE_MS 250u

/* The helper thread. thread_create gives it a 64 KB stack from the ordinary
 * heap instead of the 16 KB static array the round-5 design proposed; the
 * trade is 48 KB of MEM1 for a spawn failure that thread_create_failure_count
 * (and therefore the hang report) can actually see. */
static struct thread s_io_thread;
static struct thread_mutex s_io_lock;
static struct thread_cond s_io_wake; /* helper waits for work */
static struct thread_cond s_io_idle; /* server waits for a handle to go IDLE */
static struct region_archive* s_io_queue[REGION_OPEN_TABLE_MAX];
static size_t s_io_head;
static size_t s_io_count;
/* The handle the helper is inside right now (RIO_RUNNING), or NULL. It has
 * already left the ring, so region_io_drain_hash has to consult it too. */
static struct region_archive* s_io_current;
static bool s_io_started;    /* the helper exists */
static bool s_io_unavailable; /* creation failed once -- stay synchronous */
/* Set by region_archive_io_quiesce: no new request is accepted and the helper
 * parks after the record it is on. Never cleared -- a quiesce belongs to an
 * exit or a fault, not to a pause. */
static bool s_io_stopping;
/* Lock-free "the helper is inside a publication right now", i.e. inside
 * libfat/IOS holding the partition lock. Read from the WATCHDOG thread (prio
 * 100) and from its fault path, which must never take a mutex -- a single
 * aligned bool load lowers to one ordinary load on PPC32. */
/* Sole writer: the helper thread (RELEASE); readers: the watchdog / main
 * (ACQUIRE). Contract §7 `writer_in_io`. */
static bool s_io_in_publication;
/* Default ON. The equivalence test flips it off to produce the synchronous
 * reference bytes, and it is the one-line revert if hardware disagrees. */
static bool s_io_async_enabled = true;

/* --- G9 R19: DEFERRED REGION IO ---------------------------------------------
 * ASTRA-G9-R19-IO step 2. With experimental.g9_save_io_int = 1 the SD/FAT
 * writes of a region handle leave the server thread entirely: the payload
 * write + stdio flush, the publication and the sync barrier's fsync run on
 * the helper above as IMMUTABLE ops, one global FIFO in submission order (the
 * original write order across every handle, byte for byte). The server keeps
 * doing everything that decides WHAT is written -- allocation, the in-memory
 * index, the pending list, job ids, the frozen publication stamp -- against
 * its own state and the logical file length, and reconciles each completed
 * op on its own thread (rollback of a failed publication, the canonical
 * bitmap, release of reserved old ranges). The worker never reads a mutable
 * chunk, never reads ra->offsets/pending_* and never frees anything; the
 * server never touches the FILE* while one of that handle's ops is running
 * (record reads use independent cursors; see rio_record_file). The bounded
 * block-ID streamer still excludes the worker with rio_read_lock.
 *
 * OWNERSHIP: an op owns its record bytes (moved from the save, or copied when
 * the caller retains them). It is linked twice: into the worker FIFO
 * (s_rio_q_*, under s_io_lock, removed by the worker when it starts the op)
 * and into its handle's submission list (ra->rio_head, server-only, removed
 * and freed by the server when it RETIRES the op in rio_reconcile). Retirement
 * is strictly in submission order, and a failed payload write is retired only
 * once its job's publication has completed, so a read of that slot is served
 * from the queued bytes for exactly as long as the in-memory index names them.
 *
 * BOUNDS: legacy handles wait for the previous publication. R24 streams own
 * distinct ordered publications, reserve capacity before capture, and apply
 * explicit backpressure at the job-ring/metadata/payload limits. Metadata,
 * including shadows and completion holders, stays within REGION_IO_OPS_MAX;
 * queued payload stays within REGION_IO_BYTES_MAX (never drop/coalesce).
 * Ordinary allocation failure refuses a write retryably or drains then
 * publishes inline. See docs/g9_save_io.md for the amended timing contract.
 *
 * BARRIERS: ordinary unbatched writes, region_archive_sync, _destroy, a second
 * handle on the same path, migrations and region_archive_io_barrier_all.
 * R24 capture admission returns PENDING; its covering fence is polled before
 * DURABLE, and lifecycle/ownership barriers retain their own covering waits.
 * A queued op never satisfies any of those returns. */
enum rio_op_kind {
	RIO_OP_WRITE = 1,
	RIO_OP_PUBLISH = 2,
	RIO_OP_SYNC = 3,
	RIO_OP_CALL = 4, /* a non-region job (level.dat): ra == NULL */
};
enum rio_op_state { RIO_OP_QUEUED = 0, RIO_OP_OK = 1, RIO_OP_FAILED = 2 };
#define REGION_IO_OPS_MAX 96u
#define REGION_IO_BYTES_MAX (512u * 1024u)
#define REGION_RIO_LIVE_MAX 32

struct region_io_fence {
	struct region_archive* ra;
	struct region_io_op* op;
	bool done;
	uint32_t errors_seen, errors_done;
};
struct region_io_op {
	struct region_io_op* next;    /* worker FIFO, s_io_lock */
	struct region_io_op* ra_next; /* handle submission list, server */
	struct region_archive* ra;
	uint32_t state;               /* enum rio_op_state; worker RELEASE */
	uint32_t errors;              /* failed attempts, retained through fences */
	uint8_t kind;
	bool sticky;    /* PUBLISH: failure reported at the NEXT barrier */
	bool committed; /* PUBLISH: the header sectors flipped (worker) */
	bool pad;       /* WRITE */
	bool checkpoint_payload; /* capture owns bytes through its publication */
	int8_t job_slot;
	uint32_t spec_gen; /* the handle's speculation generation at enqueue */
	uint64_t job;   /* WRITE: the job its delta joined; PUBLISH: its job */
	struct region_io_fence* fence; /* SYNC completion, server owned */
	uint32_t value; /* WRITE: (offset << 8) | sectors */
	struct buffer data;
	/* CALL only */
	bool (*call)(void* ctx);
	void* ctx;
	/* PUBLISH only (allocated only for that kind) */
	uint32_t stamp;
	uint8_t n;
	uint16_t index[REGION_BATCH_MAX];
	uint32_t after[REGION_BATCH_MAX];
	uint32_t old[REGION_BATCH_MAX];
	bool canon[REGION_BATCH_MAX];
	struct region_io_fence completion;
};
#define RIO_OP_SMALL offsetof(struct region_io_op, stamp)

#define RIO_RESERVE_MAX 18u /* one write/overflow + publish/sync per handle */
static struct region_io_op* s_rio_reserve[RIO_RESERVE_MAX];
static unsigned s_rio_reserve_n, s_rio_owned;
static size_t s_rio_reserve_bytes;
static bool s_rio_admitting;
static void rio_op_free(struct region_io_op* op) {
	assert(s_rio_owned);
	s_rio_owned--;
	mem1_churn_release(MEM1_CHURN_IO, op);
	free(op);
}
static bool s_rio_enabled;
static struct region_io_op* s_rio_q_head; /* s_io_lock */
static struct region_io_op* s_rio_q_tail; /* s_io_lock */
static struct region_io_op* s_rio_running; /* s_io_lock */
static uint32_t s_rio_incomplete;          /* s_io_lock */
static bool s_rio_hold;                    /* s_io_lock (test seam) */
static size_t s_rio_bytes;                 /* server */
static struct region_archive* s_rio_live[REGION_RIO_LIVE_MAX]; /* server */
static size_t s_rio_live_n;                                    /* server */
static struct thread_mutex s_rio_disk;
static bool s_rio_disk_ready;
static uint32_t s_rio_stats[REGION_DEFERRED_STATS];
static void rio_backpressure(size_t incoming);
static void rio_stat(size_t slot, uint32_t n);
/* s_io_lock held. Failure consumes no FIFO position or job-ring slot. */
static bool rio_retry_locked(struct region_archive* ra) {
	struct region_io_op* op = s_rio_running;
	if(!op || (ra && op->ra != ra)
	   || __atomic_load_n(&op->state, __ATOMIC_ACQUIRE) != RIO_OP_FAILED)
		return false;
	op->ra->rio_error_seen = true;
	__atomic_store_n(&op->state, RIO_OP_QUEUED, __ATOMIC_RELEASE);
	thread_cond_broadcast(&s_io_wake);
	return true;
}
static bool rio_execute(struct region_io_op* op);
static void rio_finish(struct region_io_op* op, bool ok);
static void rio_reconcile(struct region_archive* ra);
static void rio_wait_handle(struct region_archive* ra);
static const struct region_io_op* rio_find_publish(
	const struct region_archive* ra, uint16_t index, size_t* at);
static const struct region_io_op* rio_find_write(
	const struct region_archive* ra, uint32_t value);
static const struct region_io_op* rio_find_queued_write(
	const struct region_archive* ra, uint32_t value);
static bool rio_read_lock(struct region_archive* ra);
static FILE* rio_record_file(struct region_archive* ra, uint32_t offset,
	size_t bytes);
static bool rio_record_file_close(struct region_archive* ra, FILE* file);
static void rio_read_file_close(struct region_archive* ra);
static void rio_read_unlock(bool locked);
static bool rio_publish(struct region_archive* ra, int site, bool sticky,
						bool wait);
static void rio_sync_barrier_prologue(struct region_archive* ra);
static struct region_io_op* rio_op_alloc(uint8_t kind);
static void rio_enqueue(struct region_archive* ra, struct region_io_op* op);
static void rio_wait_op(struct region_io_op* op);
static void rio_live_remove(struct region_archive* ra);
static struct buffer* s_rio_steal_next;
static void rio_shadow_prune(struct region_archive* ra, bool all);

void region_archive_deferred_io_enable(bool enabled) {
	/* Quiesced callers only (process start / test setup): no handle may be
	 * open, so nothing is queued and no occupied list was sized for the
	 * other mode. */
	assert(s_rio_live_n == 0);
	s_rio_enabled = enabled;
}
bool region_archive_deferred_io_enabled(void) { return s_rio_enabled; }
void region_archive_deferred_stats(uint32_t out[REGION_DEFERRED_STATS]) {
	for(size_t k = 0; k < REGION_DEFERRED_STATS; k++)
		out[k] = __atomic_load_n(&s_rio_stats[k], __ATOMIC_RELAXED);
}
static void rio_stat(size_t slot, uint32_t n) {
	__atomic_fetch_add(&s_rio_stats[slot], n, __ATOMIC_RELAXED);
}
static void rio_stat_peak(size_t slot, uint32_t v) {
	if(v > __atomic_load_n(&s_rio_stats[slot], __ATOMIC_RELAXED))
		__atomic_store_n(&s_rio_stats[slot], v, __ATOMIC_RELAXED);
}
/* Shared-stream exclusion retained for worker ops, the bounded block-ID
 * streamer and emergency sync. Record reads use independent streams instead;
 * libfat still serialises each individual partition operation. */
static void rio_disk_lock_uw_impl(void) {
	if(s_rio_disk_ready)
		thread_mutex_lock(&s_rio_disk);
}

static void rio_disk_lock(void) {
	unsigned previous = hw_update_span_enter(HW_US_IO_WAIT);
	rio_disk_lock_uw_impl();
	hw_update_span_leave(previous);
}
static void rio_disk_unlock(void) {
	if(s_rio_disk_ready)
		thread_mutex_unlock(&s_rio_disk);
}

/* Record one op's outcome: the job record FIRST (a reader that sees the op
 * complete must see its job's answer), then the op state. Both threads. */
static void rio_finish(struct region_io_op* op, bool ok) {
	if(op->kind == RIO_OP_PUBLISH && op->ra)
		region_job_complete(op->ra, op->job_slot, ok);
	if(!ok) {
		rio_stat(7, 1);
		__atomic_fetch_add(&s_rb_fail_epoch, 1u, __ATOMIC_RELAXED);
	}
	__atomic_store_n(&op->state, ok ? (uint32_t)RIO_OP_OK : (uint32_t)RIO_OP_FAILED,
					 __ATOMIC_RELEASE);
}
/* s_io_lock held. */
static void rio_complete_locked(struct region_io_op* op, bool ok) {
	/* Completion permits immediate server-side op retirement. Cache the
	 * archive before publishing it; never dereference op afterwards. Archive
	 * close still waits on rio_incomplete under this lock. */
	struct region_archive* ra = op->ra;
	rio_finish(op, ok);
	if(ra)
		__atomic_store_n(&ra->rio_incomplete, ra->rio_incomplete - 1,
						 __ATOMIC_RELEASE);
	s_rio_incomplete--;
}
/* M2 quiesce, s_io_lock held: every queued op completes FAILED without
 * touching the file. A dropped payload write poisons its job, so the job's
 * publication -- if it is still queued behind it -- fails too. */
static void rio_abandon_all_locked(void) {
	while(s_rio_q_head) {
		struct region_io_op* op = s_rio_q_head;
		s_rio_q_head = op->next;
		if(op->kind == RIO_OP_WRITE && op->ra)
			op->ra->rio_poison_job = op->job;
		rio_complete_locked(op, false);
	}
	s_rio_q_tail = NULL;
}
static bool rio_runnable_locked(void) {
	return s_rio_q_head != NULL && !s_rio_hold;
}

void region_archive_io_async_enable(bool enabled) {
	/* Callers must be quiesced (test setup / world teardown): flipping this
	 * while a batch is queued would strand the request. */
	s_io_async_enabled = enabled;
}
bool region_archive_io_async_enabled(void) {
	return s_io_async_enabled && !s_io_unavailable && !s_io_stopping;
}

bool region_archive_io_busy(void) {
	return __atomic_load_n(&s_io_in_publication, __ATOMIC_ACQUIRE);
}

#ifdef PLATFORM_WII
static void region_io_note_us(uint32_t us) {
	__atomic_fetch_add(&s_journal_stat[RJ_IO_BUSY_US], us, __ATOMIC_RELAXED);
	uint32_t prev
		= __atomic_load_n(&s_journal_stat[RJ_IO_MAX_US], __ATOMIC_RELAXED);
	while(us > prev
		  && !__atomic_compare_exchange_n(&s_journal_stat[RJ_IO_MAX_US], &prev,
										  us, true, __ATOMIC_RELAXED,
										  __ATOMIC_RELAXED))
		;
}
#endif

static void* region_io_entry(void* arg) {
	(void)arg;
	thread_mutex_lock(&s_io_lock);
	for(;;) {
		while((!s_io_count && !rio_runnable_locked()) || s_io_stopping) {
			/* M2 QUIESCE. Give every queued handle back to the server thread
			 * (their payload bytes are already in the file; the publication
			 * they were waiting for simply does not happen, which is exactly
			 * the state a crash leaves and which the journal replays on the
			 * next open), then park. Nothing is joined and nothing is freed:
			 * the helper's stack and control block outlive the quiesce on
			 * purpose, so a LATE IOS completion can never write into memory
			 * somebody else now owns. */
			if(s_io_stopping && s_io_count) {
				while(s_io_count) {
					struct region_archive* q = s_io_queue[s_io_head];
					s_io_head = (s_io_head + 1) % REGION_OPEN_TABLE_MAX;
					s_io_count--;
					q->io_state = RIO_IDLE;
					/* S1: the publication this job was admitted for will
					 * never run, so its record completes FAILED -- the chunks
					 * it carried are un-named on disk and must be written
					 * again, which is exactly what a crash here would leave. */
					region_job_complete(q, q->job_slot, false);
					q->job_slot = -1;
				}
				thread_cond_broadcast(&s_io_idle);
			}
			if(s_io_stopping && s_rio_q_head) {
				rio_abandon_all_locked();
				thread_cond_broadcast(&s_io_idle);
			}
			thread_cond_wait(&s_io_wake, &s_io_lock);
		}
		if(!s_io_count) {
			/* G9 R19: one deferred op, in submission order. */
			struct region_io_op* op = s_rio_q_head;
			s_rio_q_head = op->next;
			if(!s_rio_q_head)
				s_rio_q_tail = NULL;
			s_rio_running = op;
			thread_mutex_unlock(&s_io_lock);
			ptime_t op_start = region_work_start();
			__atomic_store_n(&s_io_in_publication, true, __ATOMIC_RELEASE);
			/* Fable s18 A1 / W3: demote CPU-bound RIO_OP_CALL callbacks
			 * (region_map_run inflate/NBT and level_flush_job_run size-walk/
			 * NBT/zlib level.dat flush) to priority 48 strictly on the worker
			 * thread so they never delay main (64) or preempt server (63). */
			bool demoted_call = (op->kind == RIO_OP_CALL && s_io_started);
			if(demoted_call)
				thread_set_priority(&s_io_thread, 48);
			bool op_ok = rio_execute(op);
			if(demoted_call)
				thread_set_priority(&s_io_thread, REGION_IO_THREAD_PRIORITY);
			__atomic_store_n(&s_io_in_publication, false, __ATOMIC_RELEASE);
#ifdef PLATFORM_WII
			if(s_region_profile)
				region_io_note_us(
					(uint32_t)(time_diff_s(op_start, time_get()) * 1e6f));
#else
			(void)op_start;
#endif
			thread_mutex_lock(&s_io_lock);
			while(!op_ok && op->ra
				  && __atomic_load_n(&op->ra->rio_ordered, __ATOMIC_ACQUIRE)
				  && !s_io_stopping) {
				/* An in-flight legacy attempt may have set failure bookkeeping
				 * just before the server handed this archive to R24. It has
				 * not completed: keep/retry it, not a permanently poisoned job. */
				if(op->kind == RIO_OP_WRITE && op->ra->rio_poison_job == op->job)
					op->ra->rio_poison_job = 0;
				if(op->kind == RIO_OP_PUBLISH && op->ra->rio_failed_gen == op->spec_gen)
					op->ra->rio_failed_gen = 0;
				/* Keep exact immutable bytes, slot and FIFO position on error. */
				__atomic_fetch_add(&op->errors, 1u, __ATOMIC_RELEASE);
				rio_stat(7, 1);
				__atomic_fetch_add(&s_rb_fail_epoch, 1u, __ATOMIC_RELAXED);
				__atomic_store_n(&op->state, RIO_OP_FAILED, __ATOMIC_RELEASE);
				thread_cond_broadcast(&s_io_idle);
				while(__atomic_load_n(&op->state, __ATOMIC_ACQUIRE) == RIO_OP_FAILED
					  && !s_io_stopping)
					thread_cond_wait(&s_io_wake, &s_io_lock);
				if(s_io_stopping) break;
				thread_mutex_unlock(&s_io_lock);
				__atomic_store_n(&s_io_in_publication, true, __ATOMIC_RELEASE);
				op_ok = rio_execute(op);
				__atomic_store_n(&s_io_in_publication, false, __ATOMIC_RELEASE);
				thread_mutex_lock(&s_io_lock);
			}
			rio_complete_locked(op, op_ok);
			s_rio_running = NULL;
			thread_cond_broadcast(&s_io_idle);
			continue;
		}
		struct region_archive* ra = s_io_queue[s_io_head];
		s_io_head = (s_io_head + 1) % REGION_OPEN_TABLE_MAX;
		s_io_count--;
		ra->io_state = RIO_RUNNING;
		s_io_current = ra;
		thread_mutex_unlock(&s_io_lock);

		/* Deliberately NOT charged to world_us[COMMIT]/TPS_REGION_COMMIT: that
		 * slot measures SERVER-THREAD time inside a server tick phase, and
		 * adding another thread to it would double-count against the phase
		 * totals and hide exactly the move this change makes. The helper has
		 * its own instrument -- journal-stats slot 19 (busy) and 20 (worst
		 * single publication). */
		ptime_t start = region_work_start();
		__atomic_store_n(&s_io_in_publication, true, __ATOMIC_RELEASE);
		bool ok = region_publish_pending_async(ra);
		__atomic_store_n(&s_io_in_publication, false, __ATOMIC_RELEASE);
#ifdef PLATFORM_WII
		if(s_region_profile)
			region_io_note_us(
				(uint32_t)(time_diff_s(start, time_get()) * 1e6f));
#else
		(void)start;
#endif
		journal_stat(RJ_IO_ASYNC, 1);

		thread_mutex_lock(&s_io_lock);
		if(!ok)
			ra->io_failed = true;
		ra->io_state = RIO_IDLE;
		s_io_current = NULL;
		thread_cond_broadcast(&s_io_idle);
	}
	/* Unreachable: the helper parks forever, exactly like the mesher and
	 * telemetry workers. There is no join, and no state to release. */
	return NULL;
}

/* Lazily create the helper on the first async publication request. Must be
 * called with s_io_lock NOT held. Returns false when the helper cannot exist,
 * which permanently pins the layer to the synchronous path. */
static bool region_io_start(void) {
	if(s_io_started)
		return true;
	if(s_io_unavailable)
		return false;
	if(!thread_mutex_init(&s_io_lock) || !thread_cond_init(&s_io_wake)
	   || !thread_cond_init(&s_io_idle)) {
		s_io_unavailable = true;
		return false;
	}
	/* G9 R19: the FILE* exclusion for deferred ops (rio_disk_lock). */
	if(!thread_mutex_init(&s_rio_disk)) {
		s_io_unavailable = true;
		return false;
	}
	s_rio_disk_ready = true;
	/* Pure-T1 priority 64 (REGION_IO_THREAD_PRIORITY): strictly ABOVE the
	 * local server's base priority (SERVER_THREAD_PRIORITY = 63) so once a
	 * tick's G9 boost (65) ends/caps or during checkpoints/transfers, every
	 * enqueued op and completed Starlet/SDHC IRQ immediately issues the next
	 * SD DMA (~50-150 us of fatfs/IPC setup, then blocks in IOS) instead of
	 * starving behind long save_loop/worldgen CPU bursts (which caused
	 * 6.35-6.53 s of serialized io_wait_us in real-Wii split_dims_6m). EQUAL
	 * to main/render (64): libogc/Tuxedo does NOT timeslice equal priorities,
	 * so the I/O helper never preempts a running render frame (same rule as
	 * source/platform/hw_telemetry.c and source/network/server_tick_pacing.h).
	 * CPU-bound RIO_OP_CALL callbacks (region_map_run map inflate/NBT parse
	 * and level_flush_job_run size-walk/NBT/zlib level.dat flush) temporarily
	 * drop back to 48 inside region_io_entry() so main's VI wakeup is never
	 * delayed by background CPU work.
	 * No bytes, write ordering, durability barriers, or save cadence change. */
	if(!thread_create(&s_io_thread, region_io_entry, NULL,
					  REGION_IO_THREAD_PRIORITY)) {
		s_io_unavailable = true;
		return false;
	}
	s_io_started = true;
	return true;
}

/* Wait until this handle is owned by the server thread again, and consume any
 * failure the helper latched on it. Returns false only when an asynchronous
 * publication of THIS handle failed since the last call -- the same one-shot
 * report region_archive_batch_end used to make inline. Cheap and lock-free in
 * the overwhelmingly common case (no helper, or nothing in flight). */
static bool region_io_wait_uw_impl(struct region_archive* ra, bool consume) {
	if(!s_io_started)
		return true;
	thread_mutex_lock(&s_io_lock);
	if(ra->io_state != RIO_IDLE) {
		journal_stat(RJ_IO_WAITS, 1);
		ptime_t wait_start = region_work_start();
		const ptime_t wait_wall = time_get(); /* WII1: region_work_start is 0 off-profile */
		uint32_t g9wt = g9_worst_tick_wait_begin();
		uint64_t so_wait = 0; SERVICE_OBSERVER(so_wait = service_observer_now());
		while(ra->io_state != RIO_IDLE)
			thread_cond_wait(&s_io_idle, &s_io_lock);
		g9_worst_tick_wait_end(G9WT_W_IO, g9wt);
		SERVICE_OBSERVER(service_observer_wait(G9WT_W_IO, so_wait, service_observer_now()));
		region_journal_note_us(RJ_IO_WAIT_US, wait_start);
		if(s_map_attempt) { /* WII1: a wait inside a held-map step */
			uint64_t us = time_diff_us(wait_wall, time_get());
			s_map_attempt_waits++;
			s_map_attempt_wait_site = s_io_wait_site_cur;
			if(us > s_map_attempt_wait_max_us)
				s_map_attempt_wait_max_us = us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
		}
	}
	bool failed = consume && ra->io_failed;
	if(consume)
		ra->io_failed = false;
	thread_mutex_unlock(&s_io_lock);
	return !failed;
}

static bool region_io_wait(struct region_archive* ra, bool consume) {
	unsigned uw_previous = hw_update_span_enter(HW_US_IO_WAIT);
	bool uw_result = region_io_wait_uw_impl(ra, consume);
	hw_update_span_leave(uw_previous);
	return uw_result;
}
/* WII1 (Opus CHANGE 1): the tick-side look at a handle that never waits.
 * True when no publication of this handle is in flight; the completed ops
 * are then reconciled (the same non-blocking walk every public entry does
 * after its wait), so region_archive_save_state answers DURABLE for a job
 * the helper finished. False means "still writing": the caller comes back
 * next tick instead of paying the SD write. */
bool region_archive_settled_nowait(struct region_archive* ra) {
	assert(ra);
	if(!s_io_started) {
		rio_reconcile(ra);
		return true;
	}
	thread_mutex_lock(&s_io_lock);
	const bool idle = ra->io_state == RIO_IDLE;
	thread_mutex_unlock(&s_io_lock);
	if(idle)
		rio_reconcile(ra);
	return idle;
}
/* WII1: name the public entry a held-map step waited in (PC test + RESULT). */
static bool region_io_wait_at(struct region_archive* ra, bool consume,
							  const char* site) {
	s_io_wait_site_cur = site;
	return region_io_wait(ra, consume);
}
#define region_io_wait(ra, consume) region_io_wait_at((ra), (consume), __func__)

/* Drain every in-flight publication of a region file with this path hash.
 * region_archive_create calls it before registering a second handle on a path
 * some other handle may already own. */
static void region_io_drain_hash_uw_impl(uint32_t hash) {
	region_map_cancel_hash(hash);
	if(!s_io_started)
		return;
	/* G9 R19: a second handle on this path must not open the file while the
	 * worker still writes it through another handle. */
	for(size_t k = s_rio_live_n; k-- > 0;)
		if(k < s_rio_live_n && s_rio_live[k]->path_hash == hash) {
			struct region_archive* other = s_rio_live[k];
			rio_wait_handle(other);
			rio_reconcile(other);
		}
	thread_mutex_lock(&s_io_lock);
	for(;;) {
		bool busy = s_io_current && s_io_current->path_hash == hash;
		for(size_t k = 0; k < s_io_count; k++)
			if(s_io_queue[(s_io_head + k) % REGION_OPEN_TABLE_MAX]->path_hash
			   == hash)
				busy = true;
		if(!busy)
			break;
		thread_cond_wait(&s_io_idle, &s_io_lock);
	}
	thread_mutex_unlock(&s_io_lock);
}

static void region_io_drain_hash(uint32_t hash) {
	unsigned previous = hw_update_span_enter(HW_US_IO_WAIT);
	region_io_drain_hash_uw_impl(hash);
	hw_update_span_leave(previous);
}

/* Drain EVERY in-flight publication, whatever handle it belongs to. The three
 * directory-walking migrations open region files by PATH with their own FILE*,
 * outside the handle table entirely, so a path-hash drain cannot cover them:
 * they would otherwise read a file the helper is seeking and rewriting. The
 * round-5 design note claimed they drained; they did not, and this is what
 * makes the claim true. They run at world load / menu time, never in the walk
 * loop, so a full drain costs nothing measurable. */
static void region_io_drain_all_uw_impl(void) {
	region_map_cancel_hash(0);
	region_archive_io_barrier_all();
	if(!s_io_started)
		return;
	thread_mutex_lock(&s_io_lock);
	while(s_io_current || s_io_count)
		thread_cond_wait(&s_io_idle, &s_io_lock);
	thread_mutex_unlock(&s_io_lock);
}

static void region_io_drain_all(void) {
	unsigned previous = hw_update_span_enter(HW_US_IO_WAIT);
	region_io_drain_all_uw_impl();
	hw_update_span_leave(previous);
}

/* M2: BOUNDED QUIESCE ON ABNORMAL EXIT.
 *
 * The helper parks forever and is never joined, so before an abnormal exit --
 * a startup EXIT_FAILURE, the fault/exit stream flush -- somebody has to stop
 * it TOUCHING ra->file while the process tears the world down. Called from the
 * same places hw_telemetry_shutdown quiesces the telemetry sender, and shaped
 * the same way (source/platform/hw_tel_stop.h): close admission, then wait a
 * BOUNDED REGION_IO_QUIESCE_MS (250 ms) for the current record to finish.
 *
 * A helper still inside IOS after the deadline is ABANDONED, not joined:
 * journal-stats slot 23 counts it, the thread stays parked (its stack and LWP
 * entry are deliberately not reclaimed, so a late IOS completion writes only
 * into memory that is still ours), and the unpublished batch is exactly the
 * crash state the journal replays on the next open. Idempotent. */
void region_archive_io_quiesce(void) {
	if(!s_io_started) {
		s_io_stopping = true; /* also blocks a helper that never spawned */
		return;
	}
	thread_mutex_lock(&s_io_lock);
	s_io_stopping = true;
	thread_cond_broadcast(&s_io_wake);
	bool busy = s_io_current != NULL || s_io_count != 0
		|| s_rio_running != NULL || s_rio_q_head != NULL;
	thread_mutex_unlock(&s_io_lock);
	for(unsigned waited = 0; busy && waited < REGION_IO_QUIESCE_MS;
		waited += 10) {
		thread_msleep(10);
		thread_mutex_lock(&s_io_lock);
		busy = s_io_current != NULL || s_io_count != 0
			|| s_rio_running != NULL || s_rio_q_head != NULL;
		thread_mutex_unlock(&s_io_lock);
	}
	if(busy)
		journal_stat(RJ_IO_ABANDONED, 1);
}

/* Hand this handle's pending batch to the helper. Returns false when the
 * request could not be made, in which case the caller publishes inline. */
static bool region_io_request(struct region_archive* ra) {
	if(!region_archive_io_async_enabled() || !region_canon_trusted(ra)
	   || !region_io_start())
		return false;
	thread_mutex_lock(&s_io_lock);
	/* The drain that preceded this call left the handle IDLE, and only the
	 * server thread enqueues, so there is always room. Fail closed anyway
	 * rather than overwrite a live slot. */
	bool room = !s_io_stopping && ra->io_state == RIO_IDLE
		&& s_io_count < REGION_OPEN_TABLE_MAX;
	if(room) {
		/* S1: ADMISSION MINTS THE COMPLETION RECORD, on the server thread and
		 * before the helper can see the handle. The helper then only stores
		 * this job's outcome into the slot -- it never mints an id and never
		 * touches the ring's bookkeeping. */
		ra->job_slot = (int8_t)region_job_reserve(ra);
		s_io_queue[(s_io_head + s_io_count) % REGION_OPEN_TABLE_MAX] = ra;
		s_io_count++;
		ra->io_state = RIO_QUEUED;
	}
	thread_mutex_unlock(&s_io_lock);
	if(room)
		thread_cond_broadcast(&s_io_wake);
	return room;
}

/* --- M3: THE PUBLICATION EPOCH ---------------------------------------------
 * A write is in the file the moment region_archive_commit_buffer returns, but
 * the ON-DISK INDEX does not name it until the batch it joined is published --
 * which, since round 5, can be a whole batch window later and on another
 * thread. server_world.c used to clear the chunk's `modified` bit as soon as
 * region_archive_set_chunk returned true and then FREE the chunk, so a failed
 * publication silently reverted that chunk to its old on-disk content with
 * nothing left in memory to re-save.
 *
 * `save_epoch` names the batch a write joins.
 *
 * S1 (2026-09-09). THE EPOCH NO LONGER CLASSIFIES A WRITE. It used to: a
 * publication of E either made E durable and advanced to E+1, or FAILED and
 * did NOT advance, and region_archive_save_state compared a caller's recorded
 * epoch against cumulative `durable_epoch` / `failed_epoch` high-water marks.
 * That could not separate two jobs. On failure the epoch stayed on E, so the
 * NEXT batch -- a completely different set of deltas -- reused E; when that
 * one succeeded it set durable_epoch = E, and save_state (which tests durable
 * first) then reported the EARLIER, FAILED job's chunks as DURABLE. Its only
 * consumer, server_world_reconcile_pending_saves, cleared their save_pending
 * bit and never re-dirtied them, so the newest state of a resident chunk was
 * lost with no failure visible anywhere. A cumulative high-water mark simply
 * cannot answer "did THAT job land"; a per-job record can.
 *
 * So the epoch is now a strict ordering counter -- consumed by every
 * publication, successful or failed, so no two jobs ever share one -- and the
 * answer comes from the completion ring below. */
uint32_t region_archive_save_epoch(const struct region_archive* ra) {
	assert(ra);
	return __atomic_load_n(&ra->save_epoch, __ATOMIC_ACQUIRE);
}

/* Process-wide, never reused. Only ever advanced on the SERVER thread: the two
 * allocation sites are the delta join (region_archive_commit_buffer) and the
 * reservation the server makes before a publication is queued or run. The
 * helper thread never mints an id. */
static uint64_t s_job_next = 1;

uint64_t region_archive_last_join_job(const struct region_archive* ra) {
	assert(ra);
	return ra->last_join_job;
}

uint64_t region_archive_save_job(const struct region_archive* ra) {
	assert(ra);
	/* The deltas already in the pending list belong to `cur_job`; if there are
	 * none, the write this caller is about to issue mints the next id. Sample
	 * BEFORE the write, and on the server thread, so the two agree. */
	return ra->cur_job ? ra->cur_job : s_job_next;
}

static bool region_job_is_parked_failed(const struct region_archive* ra,
										uint64_t id);

enum region_save_state region_archive_save_state(
	const struct region_archive* ra, uint64_t job) {
	assert(ra);
	if(!job)
		return REGION_SAVE_DURABLE; /* nothing was ever recorded */
	/* A token minted before this handle existed (the same region closed and
	 * reopened through the world LRU) can never be matched against this
	 * incarnation's records. Answer FAILED -- write it again -- rather than
	 * let a numerically-adjacent id of THIS handle answer for it. */
	if(job < ra->job_base)
		return REGION_SAVE_FAILED;
	/* G9 R19: a publication the server has not yet RECONCILED (its rollback
	 * and bitmap not applied) answers PENDING whatever the worker recorded:
	 * completion becomes visible on the server thread only, in order. */
	for(const struct region_io_op* op = ra->rio_head; op; op = op->ra_next)
		if(op->kind == RIO_OP_PUBLISH && op->job == job)
			return REGION_SAVE_PENDING;
	if(region_job_is_parked_failed(ra, job))
		return REGION_SAVE_FAILED;
	if(job <= ra->job_durable_below)
		return REGION_SAVE_DURABLE;
	for(uint8_t k = 0; k < ra->job_count; k++) {
		const struct region_job_record* r
			= &ra->job_ring[(ra->job_head + k) % REGION_JOB_RECORDS];
		if(r->id == job)
			return (enum region_save_state)__atomic_load_n(&r->state,
														   __ATOMIC_ACQUIRE);
	}
	/* Still joining deltas, or not minted yet (the caller sampled the id its
	 * write WOULD take and the write turned out to add no delta -- the round-4
	 * identical-record short-circuit; region_archive_chunk_pending is what
	 * resolves that case for the caller). */
	if(job == ra->cur_job || job >= s_job_next)
		return REGION_SAVE_PENDING;
	/* Named, completed, and no longer in the ring: only reachable when a
	 * FAILED record was evicted to make room (see REGION_JOB_RECORDS). Answer
	 * FAILED, never DURABLE -- a needless re-save costs a write, a false
	 * durable loses the chunk. */
	return REGION_SAVE_FAILED;
}

/* Reserve the ring slot the NEXT publication of this handle will complete
 * into. SERVER THREAD ONLY, and always before the job can start running.
 *
 * Folding: a record at the HEAD that completed DURABLE is dropped and its id
 * becomes `job_durable_below`. Ids are minted in increasing order and appended
 * in that order, so the head is always this handle's lowest live id, and
 * "every id <= job_durable_below completed DURABLE" is exactly what the
 * dropped record said -- the fold loses nothing. A FAILED head is parked in
 * `job_failed` (consulted by save_state BEFORE the durable fold) so a later
 * DURABLE fold can never raise job_durable_below past it; only the PENDING
 * tail stops the fold, so the ring is never full in practice. */
/* Park a FAILED job id outside the ring. Overflow retires the oldest parked
 * id by raising job_base past it: ids below job_base answer FAILED (the safe
 * direction -- at worst one extra re-save), never DURABLE. */
static void region_job_park_failed(struct region_archive* ra, uint64_t id) {
	if(ra->job_failed_count == REGION_JOB_FAILED_MAX) {
		uint64_t oldest = ra->job_failed[ra->job_failed_head];
		if(oldest + 1 > ra->job_base)
			ra->job_base = oldest + 1;
		ra->job_failed_head
			= (uint8_t)((ra->job_failed_head + 1) % REGION_JOB_FAILED_MAX);
		ra->job_failed_count--;
	}
	ra->job_failed[(ra->job_failed_head + ra->job_failed_count)
				   % REGION_JOB_FAILED_MAX] = id;
	ra->job_failed_count++;
}

static bool region_job_is_parked_failed(const struct region_archive* ra,
										uint64_t id) {
	for(uint8_t k = 0; k < ra->job_failed_count; k++)
		if(ra->job_failed[(ra->job_failed_head + k) % REGION_JOB_FAILED_MAX] == id)
			return true;
	return false;
}

static int region_job_reserve(struct region_archive* ra) {
	if(!ra->cur_job)
		ra->cur_job = s_job_next++;
	while(ra->job_count) {
		struct region_job_record* head = &ra->job_ring[ra->job_head];
		uint32_t state = __atomic_load_n(&head->state, __ATOMIC_ACQUIRE);
		if(state == (uint32_t)REGION_SAVE_DURABLE) {
			ra->job_durable_below = head->id;
		} else if(state == (uint32_t)REGION_SAVE_FAILED) {
			/* Astra consult 2026-09-10 / contract §2: a FAILED record must
			 * never be dropped by pressure -- a later DURABLE fold would
			 * raise job_durable_below past its id and certify the failed
			 * save. Park the id where save_state checks it BEFORE the fold. */
			region_job_park_failed(ra, head->id);
		} else {
			break; /* PENDING: the in-flight tail */
		}
		ra->job_head = (uint8_t)((ra->job_head + 1) % REGION_JOB_RECORDS);
		ra->job_count--;
	}
	if(ra->job_count == REGION_JOB_RECORDS) {
		/* Explicit backpressure; no worker-owned slot may be reused. */
		rio_stat(4, 1);
		struct region_io_op* first = ra->rio_head;
		while(first && first->kind != RIO_OP_PUBLISH) first = first->ra_next;
		assert(first);
		rio_wait_op(first);
		rio_reconcile(ra);
		return region_job_reserve(ra);
	}
	int slot = (ra->job_head + ra->job_count) % REGION_JOB_RECORDS;
	ra->job_ring[slot].id = ra->cur_job;
	__atomic_store_n(&ra->job_ring[slot].state,
					 (uint32_t)REGION_SAVE_PENDING, __ATOMIC_RELEASE);
	ra->job_count++;
	/* The id now belongs to the record; the deltas that join AFTER this
	 * reservation are a new job. */
	ra->cur_job = 0;
	return slot;
}

/* Record one job's outcome. Called from the server thread (inline
 * publications) and from the region I/O helper (async publications and the M2
 * quiesce abandon); it writes the ONE atomic field of a slot the server
 * reserved, and touches no other ring state. */
static void region_job_complete(struct region_archive* ra, int slot, bool ok) {
	if(slot < 0)
		return;
	__atomic_store_n(&ra->job_ring[slot].state,
					 (uint32_t)(ok ? REGION_SAVE_DURABLE : REGION_SAVE_FAILED),
					 __ATOMIC_RELEASE);
}

/* M3: is THIS chunk one of the deltas the current batch has still to publish?
 * The epoch alone cannot answer it: region_archive_set_chunk short-circuits a
 * write whose stored record is already byte-identical (round 4), so a caller
 * that got `true` back may have contributed nothing to any batch and is
 * durable already. Only ever called while the handle is server-owned (every
 * public entry point waits first), so pending_count is stable here. */
bool region_archive_chunk_pending(const struct region_archive* ra, w_coord_t x,
								  w_coord_t z) {
	assert(ra);
	if(CHUNK_REGION_COORD(x) != ra->x || CHUNK_REGION_COORD(z) != ra->z)
		return false;
	uint16_t index = (uint16_t)((x & (REGION_SIZE - 1))
								+ (z & (REGION_SIZE - 1)) * REGION_SIZE);
	for(size_t k = 0; k < ra->pending_count; k++)
		if(ra->pending_index[k] == index)
			return true;
	/* G9 R19: still waiting on an un-retired publication. */
	return rio_find_publish(ra, index, NULL) != NULL;
}

/* Consume the sticky "the last publication of this handle FAILED" flag. Set by
 * region_publish_pending_at, and while it is set NO further publication is
 * attempted -- that is the "refuse batch N+1 until N's failure is surfaced"
 * rule: without it a second batch could publish, advance the epoch past the
 * failure and make the failed batch's chunks look durable. Consumed by the
 * three seams that REPORT a publication failure to the caller
 * (region_archive_batch_end / _sync / _destroy), each of which then retries
 * the publication in the same call. */
static bool region_publish_block_consume(struct region_archive* ra) {
	if(!ra->publish_blocked)
		return true;
	ra->publish_blocked = false;
	return false;
}

/* Zero a salvaged index entry in memory AND on disk. Beta's constructor
 * leaves the torn entry on disk (in-memory skip only) -- a latent flaw we do
 * NOT reproduce: a stale past-EOF entry left in the header RESURRECTS as a
 * valid-looking claim once later appends grow the file past its range, and
 * then aliases sectors belonging to newly saved chunks. Observed live on the
 * world-120 repro (2026-07-30): after one session's autosave grew r.-1.0.mcr
 * to 65 sectors, the zombie 63x2 entry collided with the fresh chunks written
 * at 63 and 64. Save-file I/O robustness is not simulation semantics, so
 * safety outranks literal RegionFile parity here. A failed repair write is
 * loud but non-fatal: the in-memory zero keeps THIS session safe, and the
 * next clean open retries the repair. */
static bool region_salvage_slot(struct region_archive* ra, size_t k,
								const char* why, bool persist) {
	bool repaired = false;
	uint32_t old = ra->offsets[k];
	/* No bytes exist for a zero allocation or an extent starting beyond EOF.
	 * Keep the old in-memory salvage even if evidence storage is unavailable.
	 * Header sectors are evidence, not a claimed chunk payload. */
	long physical;
	if(fseek(ra->file, 0, SEEK_END) || (physical = ftell(ra->file)) < 0) {
		region_result(ra, REGION_RESULT_TRANSIENT, "salvage_size_io");
		return false;
	}
	bool has_bytes = (old & 255)
		&& ((uint64_t)(old >> 8) * REGION_SECTOR_SIZE < (uint64_t)physical);
	if(has_bytes && !region_quarantine_slot(ra, k, why))
		return false;
	if(!has_bytes)
		fprintf(stderr,
				"[chunk_quarantine] %s slot=%zu: no payload bytes; in-memory "
				"salvage, quarantine not required\n",
				string_get_cstr(ra->file_name), k);
	if(has_bytes)
		ra->recovered[k / 32] |= UINT32_C(1) << (k % 32);
	if(persist)
		repaired = file_overwrite_index(ra->file, k, 0);
	fprintf(stderr,
			"[region %s] local chunk (%d,%d): %s (offset=%u sectors=%u)"
			" -> chunk treated ABSENT%s\n",
			string_get_cstr(ra->file_name), (int)(k % REGION_SIZE),
			(int)(k / REGION_SIZE), why, old >> 8, old & 0xFF,
			repaired ? ", header repair written"
					 : persist ? ", header repair FAILED"
							   : " for this session only");
	region_offset_store(ra, k, 0);
	if(!persist)
		return false;
	if(!repaired)
		fprintf(stderr,
				"[region %s] REPAIR WRITE FAILED for entry %u -- the torn "
				"entry stays on disk and may alias future chunk data\n",
				string_get_cstr(ra->file_name), (unsigned)k);
	return repaired;
}

/* Reserve [start, end) so no new payload is ever placed there. Coalesces into
 * an existing range when it touches or overlaps one, which keeps the common
 * torn-write case at a single entry. If the list is full the range degrades to
 * the append floor -- conservative, never unsafe. */
static void region_reserve_range(struct region_archive* ra, uint32_t start,
								 uint32_t end) {
	if(end <= start)
		return;

	for(size_t k = 0; k < ra->preserved_count; k++) {
		if(start <= ra->preserved_end_sector[k]
		   && ra->preserved_start[k] <= end) {
			if(start < ra->preserved_start[k])
				ra->preserved_start[k] = start;
			if(end > ra->preserved_end_sector[k])
				ra->preserved_end_sector[k] = end;
			return;
		}
	}

	if(ra->preserved_count >= REGION_PRESERVED_MAX) {
		if(end > ra->preserved_floor)
			ra->preserved_floor = end;
		return;
	}

	ra->preserved_start[ra->preserved_count] = start;
	ra->preserved_end_sector[ra->preserved_count] = end;
	ra->preserved_count++;
}

/* THE single definition of "where may a payload of `sectors` start?".
 *
 * Returns the lowest offset >= `offset` at which [off, off+sectors) touches
 * neither the degraded floor nor any exact reserved range. Returning `offset`
 * unchanged therefore means "this placement is already legal".
 *
 * Both allocation paths MUST go through this. They used not to: the free-gap
 * search consulted only the exact-range array while the append path checked
 * the floor as well. When the array overflowed (>REGION_PRESERVED_MAX distinct
 * claims) or a salvage flush failed, the reservation existed ONLY as the floor
 * -- invisible to the gap search. A gap below the floor was handed out and the
 * new payload landed on sectors the on-disk index still named: silent loss of
 * save data, in precisely the damaged-file case this preservation exists to
 * survive. Two callers with two different notions of "reserved" is the defect;
 * one shared notion is the fix.
 *
 * Honouring the floor here is also what makes the two "degrades to the
 * conservative APPEND FLOOR" claims (region_reserve_range, the salvage-flush
 * failure) true rather than aspirational: with a nonzero floor, reuse below it
 * stops and the allocator appends, which is exactly the pre-range behaviour
 * those comments promise. preserved_floor is 0 on a healthy handle, so the
 * common path is untouched. */
static uint32_t region_sanitize_offset(const struct region_archive* ra,
									   uint32_t offset, uint32_t sectors) {
	if(offset < ra->preserved_floor)
		offset = ra->preserved_floor;

	/* Iterate to a fixed point: stepping past one reserved range can move the
	 * allocation into another, so a single pass is not enough. Bounded by
	 * preserved_count because each pass that moves `offset` clears at least one
	 * range permanently (ranges never move backwards). */
	for(size_t pass = 0; pass <= ra->preserved_count + 1; pass++) {
		bool moved = false;
		uint32_t pinned = region_map_pin_skip(ra, offset, sectors);
		if(pinned != offset) {
			offset = pinned;
			moved = true;
		}
		for(size_t k = 0; k < ra->preserved_count; k++)
			if(offset < ra->preserved_end_sector[k]
			   && ra->preserved_start[k] < offset + sectors) {
				offset = ra->preserved_end_sector[k];
				moved = true;
			}
		if(!moved)
			break;
	}
	return offset;
}

/* Record the exact sector RANGE a suppressed claim covers, so the allocator can
 * step around it instead of appending past it forever. See the struct comment
 * in region_archive.h for why these cannot simply join occupied_sorted. */
static void region_reserve_suppressed_claim(struct region_archive* ra,
										 uint32_t value) {
	uint32_t offset = value >> 8;
	uint32_t sectors = value & 0xFF;
	if(!CHUNK_EXISTS(offset, sectors))
		return;
	region_reserve_range(ra, offset, offset + sectors);
}

/* Overlap variant: the sorted occupied list holds packed values, not slot
 * indices; with duplicate values any one slot is a correct claimant to drop.
 * NEVER persists -- see the caller for why. */
static bool region_entry_salvage(struct region_archive* ra, uint32_t value,
								 const char* why) {
	for(size_t k = 0; k < REGION_SIZE * REGION_SIZE; k++) {
		if(ra->offsets[k] == value) {
			region_reserve_suppressed_claim(ra, value);
			(void)region_salvage_slot(ra, k, why, false);
			return ra->offsets[k] == 0;
		}
	}
	return false;
}

/* An allocation may include the physical partial tail sector, but only a
 * completely present declared record is readable. This deliberately checks
 * framing, not zlib/NBT validity: full-sector records retain the same
 * disk-authoritative policy and the normal reader performs that validation. */
static bool region_partial_record_complete(struct region_archive* ra,
										 uint32_t offset, uint32_t sectors,
										 unsigned long file_bytes,
										 const struct region_io_op* candidate) {
	if(offset > file_bytes / REGION_SECTOR_SIZE)
		return false;
	unsigned long start = (unsigned long)offset * REGION_SECTOR_SIZE;
	if(start > file_bytes || file_bytes - start < sizeof(uint32_t))
		return false;
	uint32_t value = (offset << 8) | sectors;
	const struct region_io_op* write = candidate && candidate->value == value
		? candidate : rio_find_write(ra, value);
	unsigned long length;
	if(write) {
		/* The FIFO's immutable payload is authoritative until retirement,
		 * just as for read-after-write. This is a framing check, NOT durable
		 * success: failed writes/publications still fail their own barriers. */
		length = (unsigned long)write->data.len + 1;
	} else {
		/* Only an indexed record that actually uses the partial tail needs
		 * disk framing. Do not take the worker's SD mutex merely because the
		 * file has an unindexed partial tail (normal non-padding gap writes). */
		FILE* file = rio_record_file(ra, offset, sizeof(uint32_t));
		uint32_t disk_length = 0;
		if(file)
			clearerr(file);
		bool ok = file && fseek(file, (long)start, SEEK_SET) == 0
			&& fread_u32(&disk_length, file);
		if(!rio_record_file_close(ra, file))
			ok = false;
		if(!ok) {
			region_result(ra, REGION_RESULT_TRANSIENT, "partial_record_io");
			return false;
		}
		length = disk_length;
	}
	if(length < 2)
		return false;
	unsigned long allocation = (unsigned long)sectors * REGION_SECTOR_SIZE;
	return length <= allocation - sizeof(uint32_t)
		&& (unsigned long)length <= file_bytes - start - sizeof(uint32_t);
}

/* Two callers, two contracts:
 *
 * - salvage=false (the WRITE-path validator, region_archive_set_blocks): any
 *   malformed/out-of-file/overlapping range FAILS the call so the two-phase
 *   commit rolls back -- a candidate write may never be "repaired" by dropping
 *   a chunk. Unchanged fail-closed behavior (test_region_archive_safety).
 *
 * - salvage=true (OPEN time, region_archive_create): per-chunk tolerance,
 *   matching Beta. A power cut between the payload append and its flush leaves
 *   an index entry pointing past EOF; Beta's RegionFile constructor skips such
 *   an entry in the sector map (RegionFile.java:70) and its read returns null
 *   ("invalid sector", :124-126) so ONLY that chunk regenerates. Our old
 *   whole-region reject turned one torn entry into a bricked world: the
 *   fail-closed loader refused every chunk of the region, and the populate
 *   loop retried forever -- the 2026-07-30 "New World 120" hang, chunk (-5,0),
 *   r.-1.0.mcr header said offset=63 sectors=2 on a 63-sector file. */
static bool rebuild_occupied_list_with_write(struct region_archive* ra,
								  uint32_t file_sectors,
								  unsigned long file_bytes, bool salvage,
								  const struct region_io_op* candidate) {
	assert(ra);

	bool salvaged = false;
	int persisted = 0;
	uint32_t repair_end = 0;
	ra->occupied_index = 0;
	ra->occupied_sorted[ra->occupied_index++] = (0 << 8) | 2;

	for(size_t k = 0; k < REGION_SIZE * REGION_SIZE; k++) {
		uint32_t offset = ra->offsets[k] >> 8;
		uint32_t sectors = ra->offsets[k] & 0xFF;

		if(ra->offsets[k] == 0)
			continue;

		bool allocation_fits = CHUNK_EXISTS(offset, sectors)
			&& offset <= file_sectors && sectors <= file_sectors - offset;
		bool uses_partial_tail = allocation_fits
			&& (file_bytes % REGION_SECTOR_SIZE) != 0
			&& offset + sectors == file_sectors;
		bool record_complete = !uses_partial_tail
			|| region_partial_record_complete(
				ra, offset, sectors, file_bytes, candidate);
		if(!allocation_fits || !record_complete) {
			if(ra->result == REGION_RESULT_TRANSIENT && !record_complete) return false;
			if(!salvage)
				return false;
			/* PERSIST ONLY WHAT IS DEAD BEYOND DOUBT (hardened 2026-07-31 after
			 * adversarial review found the first version unbounded).
			 *
			 * Two ways this test can fire, with very different certainty:
			 *  - the entry is structurally malformed, or it STARTS at or past
			 *    the end of the file: nothing it claims can exist. Safe to zero
			 *    on disk, and zeroing is what stops it resurrecting once later
			 *    appends grow the file past its range.
			 *  - the entry merely EXTENDS past the end (starts inside the file
			 *    but runs off it), or its declared record is truncated in the
			 *    physical tail sector. Its payload may be partly present, so
			 *    deleting the header could defeat external recovery. In-memory
			 *    only, with its full claim reserved from future allocations.
			 * And regardless of kind: a file with MANY failing entries is not
			 * one torn write, it is a truncated or structurally damaged file.
			 * Repairing it entry-by-entry would irreversibly erase most of the
			 * header. Past the cap we stop persisting entirely and say so. */
			bool starts_past_eof = offset >= file_sectors;
			bool dead_beyond_doubt
				= !CHUNK_EXISTS(offset, sectors) || starts_past_eof;
			if(persisted >= REGION_SALVAGE_PERSIST_MAX) {
				if(persisted == REGION_SALVAGE_PERSIST_MAX) {
					persisted++; /* log the refusal exactly once */
					fprintf(stderr,
							"[region %s] MORE than %d torn index entries -- the "
							"file looks truncated, NOT one torn write. Salvaging "
							"in memory only; the header is left untouched so a "
							"real recovery is still possible.\n",
							string_get_cstr(ra->file_name),
							REGION_SALVAGE_PERSIST_MAX);
				}
				dead_beyond_doubt = false;
			} else if(dead_beyond_doubt) {
				persisted++;
			}
			/* PERSIST is safe here and ONLY here: the entry points at sectors
			 * the file does not contain (or is structurally malformed), so the
			 * chunk it claims is unrecoverable no matter what we do. Zeroing it
			 * is what stops it resurrecting as a valid-looking claim once later
			 * appends grow the file past its range. */
			uint32_t claim = ra->offsets[k];
			bool repaired = region_salvage_slot(ra, k,
								!record_complete
									? "indexed record is truncated in the partial final "
									  "sector (header preserved)"
									: dead_beyond_doubt
									? "torn index entry starts past EOF or is "
									  "malformed (Beta RegionFile.java:70,:124)"
									: "index entry runs past EOF (payload may be "
									  "partly present -- header left intact)",
								dead_beyond_doubt);
			if(ra->offsets[k] != 0) return false; /* no durable evidence */
			if(repaired) {
				uint32_t end = (claim >> 8) + (claim & 0xFF);
				if(end > repair_end)
					repair_end = end;
			} else {
				region_reserve_suppressed_claim(ra, claim);
			}
			salvaged = true;
			continue;
		}

		ra->occupied_sorted[ra->occupied_index++] = ra->offsets[k];
	}

	/* SAVE BATCH: a chunk written earlier in this batch has its NEW payload on
	 * disk and in ra->offsets, but the on-disk index still names its OLD range.
	 * Until the batch publishes, that old range is the only thing a crash (or
	 * an external reader) would resolve for the chunk, so the allocator must
	 * keep treating it as occupied -- otherwise a later write in the SAME batch
	 * could be placed on top of it and a power cut before publication would
	 * leave the header pointing at foreign bytes. This is the one new
	 * invariant batching introduces; test_region_index_journal_equiv's
	 * batch-reuse case is its regression guard. */
	for(size_t k = 0; k < ra->pending_count; k++) {
		uint32_t claim = ra->pending_old[k];
		if(claim == 0 || claim == ra->offsets[ra->pending_index[k]])
			continue;
		ra->occupied_sorted[ra->occupied_index++] = claim;
	}
	/* G9 R19 (deferred IO): an un-retired publication's OLD ranges are NOT
	 * reserved here. The synchronous reference frees them before the next
	 * window's first allocation (its batch_begin waits for the publication),
	 * so the deferred allocator frees them too -- SPECULATIVELY, as if that
	 * publication had already succeeded -- and allocates exactly the same
	 * sectors. That is safe only because of the worker's FIFO: every op that
	 * could write into such a range is queued AFTER the publication, so it
	 * runs only once that publication is durable; and if the publication
	 * FAILS (the disk still names the old ranges) the worker aborts every
	 * later op of the handle that was allocated under the speculation
	 * (rio_spec_gen), before it touches the file. See rio_exec_* and
	 * rio_settle_publish. */

	qsort(ra->occupied_sorted, ra->occupied_index, sizeof(uint32_t),
		  sort_region_chunks);

	uint32_t prev_end = 2;
	size_t out = 1;
	for(size_t k = 1; k < ra->occupied_index; k++) {
		uint32_t offset = ra->occupied_sorted[k] >> 8;
		uint32_t sectors = ra->occupied_sorted[k] & 0xFF;

		if(offset < prev_end) {
			if(!salvage)
				return false;
			/* Beta reads both overlapping claimants; our allocator needs a
			 * non-overlapping occupied list for copy-on-write placement, so
			 * the later-starting claimant is dropped for THIS SESSION.
			 *
			 * DELIBERATELY NOT PERSISTED (adversarial review, 2026-07-31).
			 * Unlike a past-EOF entry, BOTH overlapping claimants may be fully
			 * intact and readable -- the overlap only means the index is
			 * inconsistent, not that either payload is gone -- and "later
			 * starting" is an arbitrary tie-break, so the earlier entry could
			 * just as easily be the corrupt one. Zeroing this on disk would
			 * PERMANENTLY delete a possibly-good chunk and regenerate fresh
			 * terrain over the player's build. This exact case was observed
			 * live on the world-120 repro: a stale past-EOF entry overlapped
			 * two chunks that had just been saved correctly, and those FRESH
			 * chunks were the drop victims. Repairing the past-EOF entry (the
			 * branch above) is what stops the overlap arising at all. */
			if(!region_entry_salvage(ra, ra->occupied_sorted[k],
				"sector range OVERLAPS an earlier chunk")) return false;
			salvaged = true;
			continue;
		}

		prev_end = offset + sectors;
		ra->occupied_sorted[out++] = ra->occupied_sorted[k];
	}
	ra->occupied_index = out;

	// Push the header repairs to the card before any allocation trusts them.
	bool salvage_flushed = !salvaged || region_archive_flush(ra->file);
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(salvaged
	   && region_archive_test_should_fail(
		   REGION_ARCHIVE_TEST_FAIL_SALVAGE_FLUSH))
		salvage_flushed = false;
#endif
	if(salvaged && !salvage_flushed) {
		fprintf(stderr, "[region %s] salvage flush failed\n",
				string_get_cstr(ra->file_name));
		/* The on-disk repairs may not have reached the card, so every sector a
		 * repaired entry claimed must still be treated as spoken for. Only the
		 * highest end is tracked here, so this deliberately degrades to the
		 * conservative APPEND FLOOR rather than a set of ranges -- this is the
		 * salvage-AND-flush-failed path, where giving up gap reuse for the rest
		 * of the handle's life is the right trade. */
		if(repair_end > ra->preserved_floor)
			ra->preserved_floor = repair_end;
	}

	return true;
}

static bool rebuild_occupied_list(struct region_archive* ra,
								  uint32_t file_sectors,
								  unsigned long file_bytes, bool salvage) {
	return rebuild_occupied_list_with_write(ra, file_sectors, file_bytes,
		salvage, NULL);
}

// mkdir helper (mirrors screen_select_world.c's make_dir): EEXIST is fine.
static void region_make_dir(const char* path) {
#ifdef _WIN32
	_mkdir(path); // Windows (mingw) only
#else
	mkdir(path, 0777); // Wii (devkitPPC) + Linux PC: POSIX mkdir
#endif
}

static FILE* region_open_exclusive(const char* path) {
#ifdef _WIN32
	int fd = _open(path, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY,
				   _S_IREAD | _S_IWRITE);
	if(fd < 0)
		return NULL;
	FILE* f = _fdopen(fd, "wb");
	if(!f) {
		_close(fd);
		remove(path);
	}
#else
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
	if(fd < 0)
		return NULL;
	FILE* f = fdopen(fd, "wb");
	if(!f) {
		close(fd);
		remove(path);
	}
#endif
	region_filebuf_attach(f); /* before the first I/O; closed by churn_fclose */
	mem1_churn_diag_acquire(MEM1_CHURN_REGION_FILE, f, 0);
	return f;
}

bool region_archive_create_new(struct region_archive* ra, string_t world_name,
							   w_coord_t x, w_coord_t z,
							   enum world_dim dimension) {
	assert(ra && world_name);
#ifdef PLATFORM_WII
	save_path_set_world(string_get_cstr(world_name));
#endif

	if(dimension == WORLD_DIM_OVERWORLD) {
		// Direct/archive-driven world creation (tests, imports, recovery tools)
		// does not necessarily pass through the GUI's mkdir path. Create the
		// standard region directory here just as the Nether branch creates DIM-1.
		string_t region_dir;
		string_init_printf(region_dir, "%s/region",
						   string_get_cstr(world_name));
		region_make_dir(string_get_cstr(region_dir));
		string_clear(region_dir);
		string_init_printf(ra->file_name, "%s/region/r.%i.%i.mcr",
						   string_get_cstr(world_name), x, z);
	} else {
		// M5 fix: nothing ever created the DIM-1 directories (the only mkdirs
		// live in screen_select_world.c and cover saves/<world>/region only),
		// so this fopen("w") below silently FAILED for every nether region --
		// nether chunk edits and TileEntities were lost and the terrain
		// regenerated from seed each visit. Create the parents on demand.
		string_t dim_dir;
		string_init_printf(dim_dir, "%s/DIM-1", string_get_cstr(world_name));
		region_make_dir(string_get_cstr(dim_dir));
		string_cat_str(dim_dir, "/region");
		region_make_dir(string_get_cstr(dim_dir));
		string_clear(dim_dir);
		string_init_printf(ra->file_name, "%s/DIM-1/region/r.%i.%i.mcr",
						   string_get_cstr(world_name), x, z);
	}

	const char* file_name = string_get_cstr(ra->file_name);
	// create_new is reached after create() failed, but that failure is ambiguous:
	// the file may be missing, corrupt, unreadable, or temporarily unavailable.
	// O_EXCL atomically refuses every existing path, so even an external creator
	// racing this call cannot be truncated.
	FILE* f = region_open_exclusive(file_name);

	if(!f) {
		string_clear(ra->file_name);
		return false;
	}

	bool initialized = true;
	for(size_t k = 0; k < REGION_SIZE * REGION_SIZE * 2; k++) {
		if(fwrite((uint32_t[]) {0}, sizeof(uint32_t), 1, f) != 1) {
			initialized = false;
			break;
		}
	}

	if(region_churn_fclose(f) != 0)
		initialized = false;
	if(!initialized) {
		remove(string_get_cstr(ra->file_name));
		string_clear(ra->file_name);
		return false;
	}
	/* (Round-3 fix round, item 5, pre-existing gap.) create_new is reached
	 * whenever region_archive_create's own open failed for ANY reason,
	 * including "the .mcr was removed (or replaced) by something else --
	 * a repair tool, a migration, a test fixture reset -- but the .idx
	 * sidecar next to it was not". The .mcr this loop just wrote is brand
	 * new and all-zero; region_archive_create below runs recovery on it via
	 * region_index_recover, which has no way to know a journal it finds
	 * predates the file it is about to open. Left alone, a stale-but-
	 * otherwise-valid record would replay its before/after sector images
	 * onto header bytes that have nothing to do with them. Removed here,
	 * before that recovery runs, so a leftover journal from a previous
	 * archive at this path can never be replayed onto the fresh one. */
	{
		string_t stale_journal;
		string_init_printf(stale_journal, "%s.idx", file_name);
		remove(string_get_cstr(stale_journal));
		string_t stale_journal_temp;
		string_init_printf(stale_journal_temp, "%s_new",
						   string_get_cstr(stale_journal));
		remove(string_get_cstr(stale_journal_temp));
		string_clear(stale_journal_temp);
		string_clear(stale_journal);
	}
	string_clear(ra->file_name);

	return region_archive_create(ra, world_name, x, z, dimension);
}

/* McRegion's offset table is 4096 bytes (1024 big-endian entries).
 * A stdio/libfat write is NOT an atomic sector transaction. Keep a durable
 * checksummed before/after image before replacing a 512-byte header sector.
 * On load a torn sector is restored from the before image. See slice 2 doc
 * for the ordered-storage guarantee and its FAT metadata limitations. */
#define REGION_INDEX_SECTOR 512
/* The McRegion offset table is 4096 bytes, i.e. exactly this many 512-byte
 * header sectors. It is also the hard bound on how many sectors one batch can
 * touch, and therefore on the size of one journal record. */
#define REGION_INDEX_SECTORS (REGION_SIZE * REGION_SIZE * 4 / REGION_INDEX_SECTOR)
/* The McRegion header is TWO 4096-byte sectors: the offset table (header
 * sectors 0..REGION_INDEX_SECTORS-1) and the per-chunk timestamp table
 * (REGION_INDEX_SECTORS..REGION_HEADER_SECTORS-1, file bytes 4096..8191). Bit
 * 31 of a timestamp entry carries the canonical flag, so a publication that
 * has to CLEAR one journals that timestamp sector alongside its offset sectors
 * -- see THE CANONICAL FLAG'S DURABILITY. Every journal-record bound is
 * therefore REGION_HEADER_SECTORS, not REGION_INDEX_SECTORS. */
#define REGION_HEADER_SECTORS (2 * REGION_INDEX_SECTORS)
/* The 512-byte header sector holding local chunk `index`'s timestamp entry. */
#define REGION_STAMP_SECTOR(index) \
	((uint32_t)(((size_t)REGION_SIZE * REGION_SIZE + (size_t)(index)) * 4 \
				/ REGION_INDEX_SECTOR))
/* v1 (round 1): magic, sector, before, after, crc -- ONE sector per journal.
 * v2 (round 2): magic, count, count x {sector, before, after}, crc -- every
 * sector one batch touches in ONE journal. v1 records are still READ so a save
 * left behind by the round-1 build (or a power cut during it) still recovers. */
#define REGION_INDEX_JOURNAL_BYTES (12 + 2 * REGION_INDEX_SECTOR + 4)
#define REGION_INDEX_JOURNAL_ENTRY (4 + 2 * REGION_INDEX_SECTOR)
/* v3 (round 3, 2026-09-08): the journal file is opened ONCE per handle and
 * rewritten IN PLACE, sequence-gated. v1/v2 paid a create + a rename + a remove
 * per publication; on libfat each of those rewrites directory and FAT sectors,
 * and REGION_COMMIT was 3.31x baseline on the real Wii for that reason. v3 pays
 * 3 fsyncs and ZERO directory transactions per publication.
 *
 *   [0,8)    "CWIDX003"
 *   [8,12)   published_seq  -- the seq whose sectors are known durable
 *   [12,16)  reserved (0)
 *   [16,20)  "CWRC"         -- record present; zeroed = no record
 *   [20,24)  count          -- sectors in the record, 1..REGION_HEADER_SECTORS
 *   [24,28)  seq            -- monotonic within the session, >= 1
 *   [28,..)  count x {sector(4), before(512), after(512)}
 *   [..,+4)  crc32 over [16, here)
 *
 * published_seq deliberately sits OUTSIDE the crc'd region: retiring a record
 * rewrites only those four bytes and must not invalidate the record it retires
 * (a crash mid-retire must leave either a replayable record or a retired one,
 * never a torn one).
 *
 * THE INVARIANT, restated: (1) the payload is durable before any index entry
 * names it (fsync #1); (2) the record covering the before-image of EVERY sector
 * the batch touches is durable before the first of them is written (fsync #2);
 * (3) a record whose seq is not NEWER than published_seq is ignored, so a
 * record left behind by a retire whose four bytes never reached the card is a
 * no-op replay, not a rollback; (4) a torn record is refused by the crc BEFORE
 * any sector is touched, which is safe because no sector of that batch can have
 * flipped yet -- the sector writes come after fsync #2. Retiring needs no fsync
 * of its own for exactly the reason the old remove() needed none: at that point
 * live == after for every entry, so replaying the record is a no-op. */
#define REGION_JOURNAL_MAGIC "CWIDX003"
#define REGION_JOURNAL_HEAD 16
#define REGION_JOURNAL_REC_HEAD 12
#define REGION_JOURNAL_REC_BYTES(n) \
	(REGION_JOURNAL_REC_HEAD + (size_t)(n) * REGION_INDEX_JOURNAL_ENTRY + 4)
#ifdef CAVEWII_REGION_ARCHIVE_TEST
/* Deterministic fsync stall, so a test can prove WHICH THREAD pays for the
 * publication: arm it, run a batch, and read the fsync census (journal-stats
 * slot 4) the instant region_archive_batch_end returns. Synchronous, that
 * count has already grown by three; asynchronous, it has not moved and only
 * grows once the next barrier drains the helper. */
static uint32_t s_test_fsync_delay_ms;
static uint32_t s_test_fsync_fail_after;
void region_archive_test_fsync_fail_after(uint32_t n) {
	__atomic_store_n(&s_test_fsync_fail_after, n, __ATOMIC_RELEASE);
}
static bool region_test_fsync_fail(void) {
	uint32_t n = __atomic_load_n(&s_test_fsync_fail_after, __ATOMIC_ACQUIRE);
	while(n && !__atomic_compare_exchange_n(&s_test_fsync_fail_after, &n, n - 1,
		false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
	return n == 1;
}
void region_archive_test_fsync_delay(uint32_t ms) {
	__atomic_store_n(&s_test_fsync_delay_ms, ms, __ATOMIC_RELAXED);
}
/* The census counts an fsync as it is ENTERED, before the stall, so a stall
 * alone leaves a window: a helper that runs before the caller reads the census
 * has already counted (GitHub ubuntu-26.04 at ctest -j4, 2026-12-01). While
 * the gate is armed, an fsync on any thread OTHER than the arming one waits
 * here, uncounted, until the arming thread disarms it; the arming thread's own
 * fsyncs are never held, so a publication that regressed back onto it is still
 * counted at once. */
static int s_test_fsync_gate;
static unsigned long s_test_fsync_gate_owner;
void region_archive_test_fsync_gate(bool armed) {
	if(armed)
		s_test_fsync_gate_owner = (unsigned long)pthread_self();
	__atomic_store_n(&s_test_fsync_gate, armed ? 1 : 0, __ATOMIC_RELEASE);
}
static void region_test_fsync_gate_wait(void) {
	while(__atomic_load_n(&s_test_fsync_gate, __ATOMIC_ACQUIRE)
		  && (unsigned long)pthread_self() != s_test_fsync_gate_owner) {
		struct timespec ts = {0, 1000000L};
		nanosleep(&ts, NULL);
	}
}
static void region_test_fsync_delay(void) {
	uint32_t ms = __atomic_load_n(&s_test_fsync_delay_ms, __ATOMIC_RELAXED);
	if(!ms)
		return;
	struct timespec ts;
	ts.tv_sec = (time_t)(ms / 1000u);
	ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
	nanosleep(&ts, NULL);
}
#endif

static bool region_durable_uw_impl(FILE* f) {
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	region_test_fsync_gate_wait();
#endif
	journal_stat(4, 1);
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	region_test_fsync_delay();
	if(region_test_fsync_fail()) return false;
#endif
	if(fflush(f)) return false;
#ifdef _WIN32
	return _commit(_fileno(f)) == 0;
#else
	return fsync(fileno(f)) == 0;
#endif
}

static bool region_durable(FILE* f) {
	unsigned uw_previous = hw_update_span_enter(HW_US_FSYNC);
	bool uw_result = region_durable_uw_impl(f);
	hw_update_span_leave(uw_previous);
	return uw_result;
}
/* Recovery evidence is immutable: the index may change only after all three
 * files have survived flush, close and byte-for-byte readback. A completed
 * matching set is reusable after interruption; incomplete sets are skipped,
 * never overwritten. The header is kept even when the claimed extent is gone. */
/* Verification reports read/close errors separately from incomplete/different
 * evidence. Neither class is ever repaired by overwriting an existing file. */
static bool region_quarantine_verify(const char* path, const void* bytes, size_t n) {
	errno = 0;
	FILE* f = region_churn_fopen(path, "rb");
	if(!f) { errno = errno == ENOENT ? 0 : NBT_EIO; return false; }
	uint8_t block[1024];
	const uint8_t* expected = bytes;
	bool ok = true;
	for(size_t at = 0; ok && at < n;) {
		size_t take = n - at < sizeof block ? n - at : sizeof block;
		ok = fread(block, 1, take, f) == take && !memcmp(block, expected + at, take);
		at += take;
	}
	if(ok) ok = fgetc(f) == EOF;
	bool io = ferror(f) != 0;
	if(region_churn_fclose(f)) io = true;
	errno = io ? NBT_EIO : 0;
	return ok && !io;
}
static bool region_quarantine_file_valid(const char* path, size_t expected,
										 uint32_t sum) {
	errno = 0;
	FILE* f = region_churn_fopen(path, "rb");
	if(!f) { errno = errno == ENOENT ? 0 : NBT_EIO; return false; }
	uint8_t block[1024];
	uint32_t actual = 0;
	size_t total = 0, n;
	while((n = fread(block, 1, sizeof block, f)) != 0) {
		actual = (uint32_t)crc32(actual, block, (uInt)n);
		total += n;
		if(total > expected)
			break;
	}
	bool io = ferror(f) != 0;
	if(region_churn_fclose(f)) io = true;
	errno = io ? NBT_EIO : 0;
	return !io && total == expected && actual == sum;
}
static bool region_quarantine_match(const char* meta, const char* hdr,
									const char* bin, int dim, int32_t x,
									int32_t z, uint32_t claim,
									const uint8_t* raw, size_t available,
									uint32_t sum, bool* match,
									bool* complete_set) {
	*match = *complete_set = false;
	FILE* f = region_churn_fopen(meta, "rb");
	if(!f) return errno == ENOENT; /* interrupted set without a manifest */
	char text[1024];
	size_t n = fread(text, 1, sizeof text - 1, f);
	bool complete = n < sizeof text - 1 && feof(f);
	bool io = ferror(f) != 0;
	if(region_churn_fclose(f)) io = true;
	if(io) return false;
	text[n] = 0;
	int d, xx, zz;
	unsigned off, count, checksum, header_checksum;
	long physical;
	size_t bytes, missing;
	if(!complete || sscanf(text,
		"CWQUARANTINE1\ndimension=%d\nx=%d\nz=%d\nsource_offset=%u\nsource_count=%u\n"
		"physical_bytes=%ld\nbyte_count=%zu\nmissing_bytes=%zu\ncrc32=%x\nheader_crc32=%x",
		&d, &xx, &zz, &off, &count, &physical, &bytes, &missing,
		&checksum, &header_checksum) != 10) return true;
	if(bytes > 255 * REGION_SECTOR_SIZE || count > 255
	   || missing > (size_t)count * REGION_SECTOR_SIZE
	   || bytes != (size_t)count * REGION_SECTOR_SIZE - missing)
		return true;
	bool valid = region_quarantine_file_valid(bin, bytes, checksum);
	if(!valid)
		return errno != NBT_EIO;
	valid = region_quarantine_file_valid(hdr, 2 * REGION_SECTOR_SIZE,
										 header_checksum);
	if(!valid)
		return errno != NBT_EIO;
	*complete_set = true;
	if(d != dim || xx != x || zz != z || off != (claim >> 8)
	   || count != (claim & 255) || bytes != available || checksum != sum
	   || missing != (size_t)(claim & 255) * REGION_SECTOR_SIZE - available) return true;
	valid = region_quarantine_verify(bin, raw, available);
	if(!valid) return errno != NBT_EIO;
	/* Physical length and unrelated header entries may change after a failed
	 * publication. Identity is this claim plus its exact available bytes;
	 * the FIRST verified raw header remains the original forensic evidence. */
	*match = true;
	return true;
}

static bool region_quarantine_redurable(const char* path) {
	FILE* f = region_churn_fopen(path, "rb+");
	if(!f) return false;
	bool ok = region_durable(f);
	if(region_churn_fclose(f)) ok = false;
	return ok;
}
static bool region_quarantine_write(const char* path, const void* bytes,
									size_t n, bool* created) {
	FILE* f = region_open_exclusive(path);
	if(!f) return false;
	*created = true;
	bool ok = !region_recovery_fault(10)
		&& (!n || fwrite(bytes, 1, n, f) == n)
		&& !region_recovery_fault(6) && region_durable(f);
	if(region_churn_fclose(f)) ok = false;
	if(region_recovery_fault(7) || region_recovery_fault(8)) ok = false;
	return ok && region_quarantine_verify(path, bytes, n);
}
/* Only bounded catalogs are scanned; existing files are NEVER overwritten.
 * Two incomplete sets per chunk or sixteen sightings in a session stop NEW
 * evidence creation. Complete matching sets remain reusable at either limit.
 * 256 distinct sets is an explicit forensic catalog limit, not a wraparound. */
#define QUARANTINE_CHUNK_INCOMPLETE_MAX 2u
#define QUARANTINE_SESSION_INCOMPLETE_MAX 16u
#define QUARANTINE_CATALOG_MAX 256u
static bool region_quarantine_directory(const char* path) {
	struct stat st;
	if(stat(path, &st) == 0)
		return S_ISDIR(st.st_mode);
	if(errno != ENOENT)
		return false;
	region_make_dir(path);
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}
static bool region_quarantine_slot_impl(struct region_archive* ra, size_t k,
	const char* reason) {
	errno = 0;
	region_result(ra, REGION_RESULT_TRANSIENT, "quarantine_io");
	if(region_recovery_fault(1)) {
		errno = EACCES;
		return false;
	}
	const char* source = string_get_cstr(ra->file_name);
	const char* region = strrchr(source, '/');
	if(!region) {
		region_result(ra, REGION_RESULT_TRANSIENT, "quarantine_path");
		return false;
	}
	const char* parent = region;
	while(parent > source && parent[-1] != '/') parent--;
	if(parent == source) return false;
	size_t root_len = (size_t)(parent - source - 1);
	if(ra->dimension == WORLD_DIM_NETHER) {
		if(root_len < 6 || memcmp(source + root_len - 6, "/DIM-1", 6)) return false;
		root_len -= 6;
	}
	/* Explicitly checked allocations: m-string's fatal OOM policy is not
	 * suitable for recovery, which must leave the original slot untouched. */
	if(root_len > INT_MAX || strlen(source) > SIZE_MAX - 128) return false;
	size_t path_cap = strlen(source) + 128;
	char *base = malloc(path_cap), *bin = malloc(path_cap),
		*hdr = malloc(path_cap), *meta = malloc(path_cap);
	if(!base || !bin || !hdr || !meta) {
		region_result(ra, REGION_RESULT_TRANSIENT, "quarantine_oom");
		errno = ENOMEM;
		free(base); free(bin); free(hdr); free(meta); return false;
	}
	snprintf(base, path_cap, "%.*s/quarantine", (int)root_len, source);
	bool directory_ok = region_quarantine_directory(base);
	size_t base_len = strlen(base);
	snprintf(base + base_len, path_cap - base_len, "%s",
		ra->dimension == WORLD_DIM_NETHER ? "/DIM-1" : "/DIM0");
	directory_ok = directory_ok && region_quarantine_directory(base);
	uint32_t claim = ra->offsets[k];
	/* The original stream may know a longer extent than a newly opened
	 * libfat stream. Include synchronous appends as well as the open snapshot.
	 */
	if(ra->rio_read_file)
		rio_read_file_close(ra);
	unsigned long live_bytes = 0;
	uint32_t live_sectors;
	bool size_known
		= region_file_sector_count(ra->file, &live_sectors, &live_bytes);
	unsigned long expected_bytes
		= __atomic_load_n(&ra->rio_read_bytes, __ATOMIC_ACQUIRE);
	if(live_bytes > expected_bytes)
		expected_bytes = live_bytes;
	uint64_t start = (uint64_t)(claim >> 8) * REGION_SECTOR_SIZE;
	size_t allocation = (size_t)(claim & 255) * REGION_SECTOR_SIZE;
	FILE* input = NULL;
	if(region_recovery_fault(14))
		errno = EBUSY;
	else
		input = region_churn_fopen(source, "rb");
	uint8_t* header = malloc(2 * REGION_SECTOR_SIZE);
	uint8_t* raw = NULL;
	if(!header) {
		region_result(ra, REGION_RESULT_TRANSIENT, "quarantine_oom");
		errno = ENOMEM;
	}
	long physical = -1;
	size_t available = 0;
	bool ok = directory_ok && size_known && input && header
		&& !fseek(input, 0, SEEK_END)
		&& (physical = ftell(input)) >= 2 * REGION_SECTOR_SIZE
		&& !fseek(input, 0, SEEK_SET)
		&& fread(header, 1, 2 * REGION_SECTOR_SIZE, input)
			== 2 * REGION_SECTOR_SIZE;
	if(region_recovery_fault(9)) {
		region_result(ra, REGION_RESULT_TRANSIENT, "quarantine_oom");
		ok = false;
	}
	if(ok) {
		available = start < (uint64_t)physical ? (size_t)((uint64_t)physical - start) : 0;
		if(available > allocation) available = allocation;
		/* A separate read handle must not certify a short copy when the live
		 * index/size still says this allocation is completely present. */
		if(available < allocation && start + allocation <= expected_bytes) {
			region_result(ra, REGION_RESULT_TRANSIENT,
						  "quarantine_source_shrank");
			errno = EIO;
			ok = false;
		}
		raw = available ? malloc(available) : NULL;
		if(available && !raw) {
			region_result(ra, REGION_RESULT_TRANSIENT, "quarantine_oom");
			errno = ENOMEM;
		}
		ok = ok
			&& (!available
				|| (raw && start <= LONG_MAX
					&& !fseek(input, (long)start, SEEK_SET)
					&& fread(raw, 1, available, input) == available
					&& !ferror(input)));
	}
	if(input && region_churn_fclose(input)) ok = false;
	if(!ok && directory_ok && !strcmp(ra->result_reason, "quarantine_io"))
		region_result(ra, REGION_RESULT_TRANSIENT, "quarantine_source_io");
	int32_t x = (int32_t)((int64_t)ra->x * REGION_SIZE + k % REGION_SIZE);
	int32_t z = (int32_t)((int64_t)ra->z * REGION_SIZE + k / REGION_SIZE);
	uint32_t sum = ok ? (uint32_t)crc32(0, raw, (uInt)available) : 0;
	uint32_t head_sum = ok ? (uint32_t)crc32(0, header, 2 * REGION_SECTOR_SIZE) : 0;
	char metadata[1024];
	int meta_n = snprintf(metadata, sizeof metadata,
		"CWQUARANTINE1\ndimension=%d\nx=%d\nz=%d\nsource_offset=%u\nsource_count=%u\n"
		"physical_bytes=%ld\nbyte_count=%zu\nmissing_bytes=%zu\ncrc32=%08x\nheader_crc32=%08x\nreason=%s\n",
		(int)ra->dimension, (int)x, (int)z, claim >> 8, claim & 255,
		physical, available, allocation - available, sum, head_sum, reason);
	ok = ok && meta_n > 0 && (size_t)meta_n < sizeof metadata;
	uint32_t slots[QUARANTINE_CATALOG_MAX];
	size_t slot_count = 0;
	DIR* catalog = ok ? opendir(base) : NULL;
	if(ok && !catalog)
		ok = false;
	struct dirent* entry;
	char prefix[80];
	snprintf(prefix, sizeof prefix, "c.%d.%d.", (int)x, (int)z);
	while(ok) {
		errno = 0;
		entry = readdir(catalog);
		if(!entry) {
			if(errno)
				ok = false;
			break;
		}
		if(strncmp(entry->d_name, prefix, strlen(prefix)))
			continue;
		const char* tail = entry->d_name + strlen(prefix);
		char* end;
		unsigned long n = strtoul(tail, &end, 10);
		if(end == tail || n > UINT32_MAX
		   || (strcmp(end, ".bin") && strcmp(end, ".bin.header")
			   && strcmp(end, ".bin.meta")))
			continue;
		size_t i = 0;
		while(i < slot_count && slots[i] != n)
			i++;
		if(i < slot_count)
			continue;
		if(slot_count == QUARANTINE_CATALOG_MAX) {
			region_result(ra, REGION_RESULT_TRANSIENT,
						  "quarantine_catalog_limit");
			ok = false;
			break;
		}
		slots[slot_count++] = (uint32_t)n;
	}
	if(catalog && closedir(catalog))
		ok = false;
	unsigned incomplete = 0;
	bool reused = false;
	for(size_t i = 0; ok && i < slot_count; i++) {
		snprintf(bin, path_cap, "%s/c.%d.%d.%u.bin", base, (int)x, (int)z,
				 slots[i]);
		snprintf(hdr, path_cap, "%s.header", bin);
		snprintf(meta, path_cap, "%s.meta", bin);
		bool match, complete;
		ok = region_quarantine_match(meta, hdr, bin, (int)ra->dimension, x, z,
									 claim, raw, available, sum, &match,
									 &complete);
		if(!ok)
			break;
		if(!complete)
			incomplete++;
		if(match) {
			ok = region_quarantine_redurable(bin)
				&& region_quarantine_redurable(hdr)
				&& region_quarantine_redurable(meta);
			reused = ok;
			break;
		}
	}
	bool made_bin = false, made_hdr = false, made_meta = false;
	if(ok && !reused) {
		if(incomplete >= QUARANTINE_CHUNK_INCOMPLETE_MAX) {
			region_result(ra, REGION_RESULT_TRANSIENT,
						  "quarantine_chunk_incomplete_limit");
			ok = false;
		}
		if(incomplete
		   > QUARANTINE_SESSION_INCOMPLETE_MAX - s_quarantine_incomplete_seen)
			s_quarantine_incomplete_seen = QUARANTINE_SESSION_INCOMPLETE_MAX;
		else
			s_quarantine_incomplete_seen += incomplete;
		if(s_quarantine_incomplete_seen >= QUARANTINE_SESSION_INCOMPLETE_MAX) {
			region_result(ra, REGION_RESULT_TRANSIENT,
						  "quarantine_session_incomplete_limit");
			ok = false;
		}
		uint32_t n = 0;
		for(size_t i = 0; i < slot_count;) {
			if(slots[i] == n) {
				n++;
				i = 0;
			} else
				i++;
		}
		snprintf(bin, path_cap, "%s/c.%d.%d.%u.bin", base, (int)x, (int)z, n);
		snprintf(hdr, path_cap, "%s.header", bin);
		snprintf(meta, path_cap, "%s.meta", bin);
		if(ok && region_recovery_fault(12)) {
			errno = EROFS;
			ok = false;
		}
		if(ok && region_recovery_fault(13)) {
			errno = ENOSPC;
			ok = false;
		}
		if(ok)
			ok = region_quarantine_write(bin, raw, available, &made_bin)
				&& region_quarantine_write(hdr, header, 2 * REGION_SECTOR_SIZE,
										   &made_hdr)
				&& region_quarantine_write(meta, metadata, (size_t)meta_n,
										   &made_meta);
	}
	if(!ok) {
		int cause = errno;
		/* Only this attempt's exclusive creations belong to cleanup. */
		bool cleaned = true;
		if(made_meta && remove(meta))
			cleaned = false;
		if(made_hdr && remove(hdr))
			cleaned = false;
		if(made_bin && remove(bin))
			cleaned = false;
		if(!cleaned
		   && s_quarantine_incomplete_seen < QUARANTINE_SESSION_INCOMPLETE_MAX)
			s_quarantine_incomplete_seen++;
		fprintf(stderr,
				"[chunk_quarantine] REFUSED chunk=(%d,%d) reason=%s errno=%d "
				"(%s) cleanup=%s; original retained\n",
				(int)x, (int)z, ra->result_reason, cause, strerror(cause),
				cleaned ? "ok" : "failed");
		errno = cause;
	}
	if(ok) fprintf(stderr, "[chunk_quarantine] dimension=%d chunk=(%d,%d) offset=%u count=%u reason=%s bytes=%zu crc32=%08x path=%s\n",
		(int)ra->dimension, (int)x, (int)z, claim >> 8, claim & 255, reason,
		available, sum, bin);
	free(bin); free(hdr); free(meta); free(base);
	free(header); free(raw);
	if(ok && region_recovery_fault(2)) return false;
	if(ok) region_result(ra, REGION_RESULT_OK, "quarantined");
	return ok;
}

static bool region_quarantine_slot(struct region_archive* ra, size_t k,
	const char* reason) {
	bool ok = region_quarantine_slot_impl(ra, k, reason);
	/* OOM and busy/interrupted source reads retain ordinary retry behaviour.
	 * Generic record/stat/open/schema refusals never enter this operation. */
	ra->recovery_storage_refused = !ok && strcmp(ra->result_reason, "quarantine_oom")
		&& strcmp(ra->result_reason, "quarantine_source_io")
		&& errno != ENOMEM && errno != EBUSY
		&& errno != EAGAIN && errno != EINTR;
	ra->recovery_refusal_x = (w_coord_t)((int64_t)ra->x * REGION_SIZE + k % REGION_SIZE);
	ra->recovery_refusal_z = (w_coord_t)((int64_t)ra->z * REGION_SIZE + k / REGION_SIZE);
	return ok;
}

bool region_archive_quarantine(struct region_archive* ra, w_coord_t x,
	w_coord_t z, const char* reason) {
	/* Settle the existing publication machinery before taking raw evidence.
	 * No pending/live record is discarded if this barrier refuses. */
	bool synced = region_archive_sync(ra);
	if(!synced) {
		/* sync consumes asynchronous failures for its normal checkpoint caller.
		 * A load-side probe is not that caller: re-latch it for the next save.
		 */
		ra->rio_error_seen = true;
		ra->io_failed = true;
		region_result(ra, REGION_RESULT_TRANSIENT, "quarantine_sync");
		ra->recovery_storage_refused = errno == EROFS || errno == ENOSPC
			|| errno == EACCES || errno == EPERM;
		ra->recovery_refusal_x = x;
		ra->recovery_refusal_z = z;
		return false;
	}
	if(region_archive_test_recovery_synced)
		region_archive_test_recovery_synced(ra);
	size_t k = (size_t)((x & 31) + (z & 31) * 32);
	return region_quarantine_slot(ra, k, reason);
}
bool region_archive_recover_chunk(struct region_archive* ra, w_coord_t x,
	w_coord_t z) {
	if(ra->result != REGION_RESULT_CORRUPT) return false;
	const char* reason = ra->result_reason;
	if(!region_archive_quarantine(ra, x, z, reason)) return false;
	size_t k = (size_t)((x & 31) + (z & 31) * 32);
	uint32_t quarantined_claim = ra->offsets[k];
	/* sync can settle/roll back a pending publication. Re-read the current
	 * slot; the pre-barrier CORRUPT classification is no longer authority. */
	struct server_chunk check = {0};
	bool readable = region_archive_get_chunk(ra, x, z, &check, NULL, NULL);
	if(readable)
		server_chunk_arrays_free(&check);
	if(readable || ra->result != REGION_RESULT_CORRUPT
	   || ra->offsets[k] != quarantined_claim)
		return false;
	/* Suppression is session-local; original on-disk claim stays authoritative
	 * until ordinary journalled generation save replaces it. */
	region_reserve_suppressed_claim(ra, ra->offsets[k]);
	region_offset_store(ra, k, 0);
	ra->recovered[k / 32] |= UINT32_C(1) << (k % 32);
	region_result(ra, REGION_RESULT_ABSENT, "quarantined");
	return true;
}
bool region_archive_chunk_recovered(struct region_archive* ra, w_coord_t x,
	w_coord_t z) {
	size_t k = (size_t)((x & 31) + (z & 31) * 32);
	return (ra->recovered[k / 32] & (UINT32_C(1) << (k % 32))) != 0;
}

static void region_index_journal_name(string_t name, struct region_archive* ra) {
	string_init_printf(name, "%s.idx", string_get_cstr(ra->file_name));
}
/* --- v3 in-place journal primitives ---------------------------------------
 * All of these operate on a caller-supplied FILE*: at OPEN time that is a
 * short-lived read handle (ra->journal is not open yet); in session it is
 * ra->journal itself, which must never be shadowed by a second FILE* on the
 * same path -- two stdio buffers over one libfat file is exactly the silent
 * corruption region_archive_assert_owner exists to prevent. */
static bool region_journal_read_head(FILE* j, uint32_t* published) {
	uint8_t head[REGION_JOURNAL_HEAD];
	if(fseek(j, 0, SEEK_SET) || fread(head, 1, sizeof(head), j) != sizeof(head)
	   || memcmp(head, REGION_JOURNAL_MAGIC, 8))
		return false;
	uint32_t value = conv_u32_native(head + 8);
	uint32_t inverse = conv_u32_native(head + 12);
	/* published_seq is stored with its one's complement beside it. Retirement
	 * rewrites these bytes with NO barrier, so a power cut can tear them; a
	 * torn pair fails this check and the seq degrades to 0. That direction is
	 * deliberate: 0 means "replay the record", and replaying an already
	 * committed record is a no-op (live == after for every entry), whereas a
	 * spuriously HIGH seq would make the gate ignore a record that still had
	 * work to do. Doubt must always resolve towards replaying. */
	*published = (value ^ inverse) == UINT32_MAX ? value : 0;
	return true;
}
static void region_journal_fill_head(uint8_t* head, uint32_t published) {
	memset(head, 0, REGION_JOURNAL_HEAD + 4);
	memcpy(head, REGION_JOURNAL_MAGIC, 8);
	conv_native_u32(published, head + 8);
	conv_native_u32(~published, head + 12);
}
/* `clear_record` also zeroes the record magic, i.e. declares "no record here".
 * Used only by the reset paths, never by retirement (which must leave the
 * record intact so a crash mid-retire still finds a replayable no-op). */
static bool region_journal_write_head(FILE* j, uint32_t published,
									  bool clear_record) {
	uint8_t head[REGION_JOURNAL_HEAD + 4];
	region_journal_fill_head(head, published);
	size_t n = clear_record ? sizeof(head) : REGION_JOURNAL_HEAD;
	return !fseek(j, 0, SEEK_SET) && fwrite(head, 1, n, j) == n && !fflush(j);
}
/* Validate the v3 record in `j` and apply it to ra->file. Returns false only on
 * an I/O error; "no record", "stale record" and "torn record" are all HANDLED
 * outcomes that touch nothing. *restored says whether any sector was written,
 * so the caller can issue exactly one barrier for the whole replay. */
static bool region_journal_apply(struct region_archive* ra, FILE* j,
								 bool rollback, uint32_t published,
								 bool* restored) {
	*restored = false;
	uint8_t rec[REGION_JOURNAL_REC_HEAD];
	if(fseek(j, REGION_JOURNAL_HEAD, SEEK_SET))
		return false;
	if(fread(rec, 1, sizeof(rec), j) != sizeof(rec) || memcmp(rec, "CWRC", 4))
		return true; /* never written, or reset by region_journal_open */
	uint32_t count = conv_u32_native(rec + 4);
	uint32_t seq = conv_u32_native(rec + 8);
	if(count < 1 || count > REGION_HEADER_SECTORS)
		return true;
	/* SEQUENCE GATE, before the crc walk and before any sector read: a record
	 * that is not newer than the published seq has already had its after-images
	 * committed, so replaying it could only re-derive what is already there. A
	 * rollback is the caller's own failure path and is never gated. */
	if(!rollback && seq <= published)
		return true;
	/* Whole-record crc SECOND and still before any header mutation: a partial
	 * record precedes every sector flip of its own batch, so refusing it (over
	 * guessing which half is real) is the safe direction. */
	size_t body = REGION_JOURNAL_REC_BYTES(count) - 4;
	uint8_t live[REGION_INDEX_SECTOR];
	uint32_t sum = 0;
	if(fseek(j, REGION_JOURNAL_HEAD, SEEK_SET))
		return false;
	for(size_t left = body; left;) {
		size_t take = left < sizeof(live) ? left : sizeof(live);
		if(fread(live, 1, take, j) != take)
			return true; /* short file: a torn record, refused */
		sum = (uint32_t)crc32(sum, live, take);
		left -= take;
	}
	uint8_t stored[4];
	if(fread(stored, 1, sizeof(stored), j) != sizeof(stored)
	   || conv_u32_native(stored) != sum)
		return true; /* torn record, refused */
	uint8_t before[REGION_INDEX_SECTOR], after[REGION_INDEX_SECTOR];
	/* PASS 1 -- did the WHOLE record commit? An offset sector is self-contained
	 * (either image names a fully durable payload), so it is resolved on its
	 * own below and a record may still land partly committed, exactly as round
	 * 2 documented. A TIMESTAMP sector is not self-contained: the canonical
	 * flag it carries is only true of whichever record the offset entry names,
	 * so it is all-or-nothing -- kept only if every entry of the record was
	 * found committed, restored to its (already safe) before-image otherwise.
	 * See THE CANONICAL FLAG'S DURABILITY, property (b). */
	bool all_committed = !rollback;
	for(uint32_t e = 0; all_committed && e < count; e++) {
		uint8_t tag[4];
		if(fseek(j,
				 (long)(REGION_JOURNAL_HEAD + REGION_JOURNAL_REC_HEAD
						+ (size_t)e * REGION_INDEX_JOURNAL_ENTRY),
				 SEEK_SET)
		   || fread(tag, 1, sizeof(tag), j) != sizeof(tag))
			return false;
		uint32_t sector = conv_u32_native(tag);
		if(sector >= REGION_HEADER_SECTORS
		   || fseek(j, REGION_INDEX_SECTOR, SEEK_CUR)
		   || fread(after, 1, sizeof(after), j) != sizeof(after)
		   || fseek(ra->file, (long)sector * REGION_INDEX_SECTOR, SEEK_SET)
		   || fread(live, 1, sizeof(live), ra->file) != sizeof(live))
			return false;
		if(memcmp(live, after, sizeof(live)))
			all_committed = false;
	}
	if(fseek(j, REGION_JOURNAL_HEAD + REGION_JOURNAL_REC_HEAD, SEEK_SET))
		return false;
	for(uint32_t e = 0; e < count; e++) {
		uint8_t tag[4];
		if(fread(tag, 1, sizeof(tag), j) != sizeof(tag))
			return false;
		uint32_t sector = conv_u32_native(tag);
		if(sector >= REGION_HEADER_SECTORS
		   || fread(before, 1, sizeof(before), j) != sizeof(before)
		   || fread(after, 1, sizeof(after), j) != sizeof(after)
		   || fseek(ra->file, (long)sector * REGION_INDEX_SECTOR, SEEK_SET)
		   || fread(live, 1, sizeof(live), ra->file) != sizeof(live))
			return false;
		/* A timestamp sector that is not being kept goes back to its
		 * before-image; skipping the write when it already IS the before-image
		 * keeps the common "crash before any flip" replay from costing a
		 * pointless sector write and its barrier. */
		bool undo = sector >= REGION_INDEX_SECTORS
			? !all_committed && memcmp(live, before, sizeof(live))
			: memcmp(live, after, sizeof(live)) != 0;
		if(rollback || undo) {
			if(fseek(ra->file, (long)sector * REGION_INDEX_SECTOR, SEEK_SET)
			   || fwrite(before, 1, sizeof(before), ra->file) != sizeof(before))
				return false;
			*restored = true;
		}
	}
	return true;
}

/* Replay the journal against the region file. Per ENTRY: if the live sector
 * already equals the after-image, the flip committed -- leave it; otherwise (a
 * torn sector, or a crash before the write) restore the before-image.
 * `rollback` forces the before-image unconditionally -- the caller's own
 * failure path, where the batch is being abandoned.
 *
 * A multi-sector record may therefore land partly committed (sector A flipped,
 * sector B restored). That is not a weakening: the invariant this journal
 * exists to guarantee is PER CHUNK -- an on-disk index entry never names a
 * payload that is not fully durable -- and both images satisfy it (the new
 * payload was fsynced before the journal was written, the old payload stayed
 * reserved for the whole batch). Round 1 had exactly the same property; it just
 * spread it over one journal per sector. */
static bool region_index_recover(struct region_archive* ra, bool rollback) {
	/* IN SESSION the journal handle is already open and is the authority; a
	 * second stdio buffer over the same libfat file would be the corruption
	 * this module refuses everywhere else. Only the caller's own rollback path
	 * reaches here with ra->journal set, and it must touch no directory. */
	if(ra->journal) {
		uint32_t published = 0;
		bool restored = false;
		bool ok = region_journal_read_head(ra->journal, &published)
			&& region_journal_apply(ra, ra->journal, rollback, published,
									&restored);
		if(ok && restored) ok = region_durable(ra->file);
		if(ok)
			REGION_TRACE(RT_ROLLBACK, ra, rollback, restored);
		/* Retire what we just resolved: after a rollback the live sectors are
		 * the before-images, after a replay they are the after-images. Either
		 * way re-applying the record can only re-derive what is on disk, and
		 * the seq gate is how the NEXT open learns that. */
		if(ok && ra->journal_record)
			ok = region_journal_write_head(ra->journal, ra->journal_record,
										   false);
		if(ok) ra->journal_published = ra->journal_record;
		return ok && !fseek(ra->file, 0, SEEK_SET);
	}
	string_t name; region_index_journal_name(name, ra);
	/* One bounded unpublished sidecar per region. No header can refer to it
	 * until rename to .idx; remove it on load/recovery. Refuse on cleanup I/O
	 * failure so a successful load guarantees no leftover. */
	string_t temp; string_init_printf(temp, "%s_new", string_get_cstr(name));
	bool cleaned = remove(string_get_cstr(temp)) == 0 || errno == ENOENT;
	string_clear(temp);
	if(!cleaned) { string_clear(name); return false; }
	FILE* j = region_path_fopen(string_get_cstr(name), "rb");
	if(!j) { bool absent = errno == ENOENT; string_clear(name); return absent; }

	uint8_t head[12], before[REGION_INDEX_SECTOR], after[REGION_INDEX_SECTOR];
	uint8_t live[REGION_INDEX_SECTOR];
	/* v3 in place, or a v1/v2 sidecar left by an older build. */
	{
		uint8_t magic[8];
		bool is_v3 = fread(magic, 1, sizeof(magic), j) == sizeof(magic)
			&& !memcmp(magic, REGION_JOURNAL_MAGIC, 8);
		if(is_v3) {
			uint32_t published = 0;
			bool restored = false;
			bool ok3 = region_journal_read_head(j, &published)
				&& region_journal_apply(ra, j, rollback, published, &restored);
			if(ok3 && restored) ok3 = region_durable(ra->file);
			if(region_churn_fclose(j)) ok3 = false;
			/* Removed once resolved, exactly like a v1/v2 sidecar: an OPEN is
			 * not a publication, and the round-3 win is per-PUBLICATION, not
			 * per-open. Leaving it would also mean a handle that only reads
			 * chunks (which never opens the journal) inherits somebody else's
			 * record, so "after a clean open there is no journal" -- the
			 * property assert_no_journal pins -- would stop holding. */
			if(ok3) ok3 = remove(string_get_cstr(name)) == 0 || errno == ENOENT;
			string_clear(name);
			return ok3 && !fseek(ra->file, 0, SEEK_SET);
		}
		if(fseek(j, 0, SEEK_SET)) { region_churn_fclose(j); string_clear(name); return false; }
	}
	bool ok = fread(head, 1, sizeof(head), j) == sizeof(head);
	bool v2 = ok && !memcmp(head, "CWIDX002", 8);
	uint32_t count = 1;
	size_t expect = REGION_INDEX_JOURNAL_BYTES;
	if(ok && v2) {
		count = conv_u32_native(head + 8);
		ok = count >= 1 && count <= REGION_INDEX_SECTORS;
		expect = 12 + (size_t)count * REGION_INDEX_JOURNAL_ENTRY + 4;
	} else if(ok) {
		ok = !memcmp(head, "CWIDX001", 8);
	}
	/* Length + checksum FIRST, over the whole record. A partial journal
	 * precedes any header mutation, so refusing it (rather than guessing
	 * whether foreign damage occurred) is the safe direction: the header is
	 * then never salvaged from a record we do not fully trust. */
	long size = -1;
	if(ok)
		ok = !fseek(j, 0, SEEK_END) && (size = ftell(j)) >= 0
			&& (size_t)size == expect && !fseek(j, 0, SEEK_SET);
	uint32_t sum = 0;
	for(size_t left = ok ? expect - 4 : 0; ok && left;) {
		size_t take = left < sizeof(live) ? left : sizeof(live);
		ok = fread(live, 1, take, j) == take;
		if(ok) { sum = (uint32_t)crc32(sum, live, take); left -= take; }
	}
	if(ok) {
		uint8_t stored[4];
		ok = fread(stored, 1, sizeof(stored), j) == sizeof(stored)
			&& conv_u32_native(stored) == sum && fgetc(j) == EOF && !ferror(j)
			&& !fseek(j, 12, SEEK_SET);
	}

	bool restored = false;
	for(uint32_t e = 0; ok && e < count; e++) {
		uint32_t sector = conv_u32_native(head + 8); /* v1: the header IS it */
		if(v2) {
			uint8_t tag[4];
			ok = fread(tag, 1, sizeof(tag), j) == sizeof(tag);
			sector = ok ? conv_u32_native(tag) : UINT32_MAX;
		}
		ok = ok && sector < REGION_INDEX_SECTORS
			&& fread(before, 1, sizeof(before), j) == sizeof(before)
			&& fread(after, 1, sizeof(after), j) == sizeof(after)
			&& !fseek(ra->file, (long)sector * REGION_INDEX_SECTOR, SEEK_SET)
			&& fread(live, 1, sizeof(live), ra->file) == sizeof(live);
		if(ok && (rollback || memcmp(live, after, sizeof(live)))) {
			ok = !fseek(ra->file, (long)sector * REGION_INDEX_SECTOR, SEEK_SET)
				&& fwrite(before, 1, sizeof(before), ra->file) == sizeof(before);
			restored = restored || ok;
		}
	}
	if(region_churn_fclose(j)) ok = false;
	/* ONE barrier for every sector this replay restored (round 1 fsynced per
	 * sector, but a v1 record only ever held one). */
	if(ok && restored) ok = region_durable(ra->file);
	if(ok) ok = remove(string_get_cstr(name)) == 0 && region_durable(ra->file);
	string_clear(name);
	return ok && !fseek(ra->file, 0, SEEK_SET);
}
/* SUCCESS-path counterpart of region_index_recover. The journal after-images
 * ARE the live sectors: region_publish_sectors just wrote them and fsynced
 * them, so re-reading them, re-crc-ing them and memcmp-ing them against
 * themselves proves nothing -- only RETIRING the record is load-bearing.
 * (Measured: the full re-verify plus its fsync was ~27% of region_commit on the
 * PC harness.) Round 3 turned the retirement from an unlink into a four-byte
 * published_seq written in place. Still no fsync, for the same reason: the
 * region file has not been written since the sector fsync, and a record that
 * survives the retire is harmless, because the next open finds
 * live == after-image for every entry and only cleans it up. */
static bool region_index_retire(struct region_archive* ra) {
	bool ok = true;
	if(ra->journal && ra->journal_record != ra->journal_published) {
		/* Four bytes, NO fsync -- see the v3 layout comment. If they never
		 * reach the card the next open replays a record whose after-images ARE
		 * the live sectors, i.e. a no-op, which is precisely the guarantee the
		 * old unlink relied on. */
		ok = region_journal_write_head(ra->journal, ra->journal_record, false);
		if(ok) ra->journal_published = ra->journal_record;
		if(ok)
			REGION_TRACE(RT_RETIRE, ra, ra->journal_record, 0);
	}
	return ok && !fseek(ra->file, 0, SEEK_SET);
}
/* Open (creating if absent) the per-handle journal and RESET it: a fresh header
 * with published_seq 0 and no record, made durable before the first record can
 * be written. The reset is what lets the session number its records from 1
 * without having to trust a seq field recovered from a possibly torn record --
 * region_index_recover has already replayed whatever was there, so nothing in
 * the old bytes is load-bearing any more. One create + rename + fsync per
 * HANDLE, against v2's one create + rename + remove per PUBLICATION. */
static bool region_journal_open_impl(struct region_archive* ra) {
	string_t name; region_index_journal_name(name, ra);
	string_t temp; string_init_printf(temp, "%s_new", string_get_cstr(name));
	/* CREATED ATOMICALLY, via the same _new + rename the round-2 record used.
	 * A directly created .idx could be observed empty or half-written after a
	 * power cut, and the loader is deliberately FAIL-CLOSED on a journal whose
	 * magic it does not recognise -- an unreadable world rather than a silently
	 * unrepaired header. Paying one rename per HANDLE keeps that property while
	 * still removing the per-PUBLICATION directory transactions, which is the
	 * cost this round exists to remove. Every later write is in place. */
	uint8_t head[REGION_JOURNAL_HEAD + 4];
	region_journal_fill_head(head, 0);
	FILE* t = region_path_fopen(string_get_cstr(temp), "wb");
	bool ok = t && fwrite(head, 1, sizeof(head), t) == sizeof(head)
		&& region_durable(t);
	if(t && region_churn_fclose(t))
		ok = false;
	if(ok)
		ok = (remove(string_get_cstr(name)) == 0 || errno == ENOENT)
			&& rename(string_get_cstr(temp), string_get_cstr(name)) == 0;
	if(!ok)
		remove(string_get_cstr(temp));
	if(ok) {
		ra->journal = region_path_fopen(string_get_cstr(name), "r+b");
		ok = ra->journal != NULL;
	}
	string_clear(temp);
	string_clear(name);
	if(!ok)
		return false;
	ra->journal_seq = 1;
	ra->journal_record = 0;
	ra->journal_published = 0;
	/* The directory-transaction cost this open just paid (create + fsync +
	 * remove + rename): once per WRITING handle, not once per publication. */
	journal_stat(RJ_JOURNAL_OPENS, 1);
	REGION_TRACE(RT_JOURNAL_OPEN, ra, 0, 0);
	return true;
}
static bool region_journal_open(struct region_archive* ra) {
	ptime_t start = region_work_start();
	bool ok = region_journal_open_impl(ra);
	region_path_profile_end(start);
	return ok;
}

static void region_journal_close(struct region_archive* ra, bool discard) {
	if(!ra->journal)
		return;
	region_churn_fclose(ra->journal);
	ra->journal = NULL;
	/* Only when nothing is left to replay. A record the handle could not retire
	 * must survive for the next open -- deleting it would throw away the one
	 * artefact that can repair a half-flipped header. */
	if(discard && ra->journal_record == ra->journal_published) {
		string_t name; region_index_journal_name(name, ra);
		remove(string_get_cstr(name));
		string_clear(name);
		/* The other directory-transaction cost: the remove at destroy. */
		journal_stat(RJ_JOURNAL_DESTROYS, 1);
		REGION_TRACE(RT_JOURNAL_REMOVE, ra, 0, 0);
	}
}
/* The distinct 512-byte header sectors this batch touches, ascending. At most
 * REGION_HEADER_SECTORS of them, whatever REGION_BATCH_MAX is.
 *
 * The OFFSET sector of every delta, AND that delta's TIMESTAMP sector -- every
 * one of them, not just the ones whose canonical bit has to be cleared. The
 * per-chunk stamp this layer owes each published chunk is written from this
 * record too, so the whole timestamp table is only ever touched under a crc'd
 * before/after image and a torn sector always has something to be repaired
 * from. See THE CANONICAL FLAG'S DURABILITY. */
static void region_sectors_insert(uint32_t* out, size_t* n, uint32_t s) {
	size_t i = 0;
	while(i < *n && out[i] < s)
		i++;
	if(i < *n && out[i] == s)
		return;
	for(size_t jj = *n; jj > i; jj--)
		out[jj] = out[jj - 1];
	out[i] = s;
	(*n)++;
}
/* G9 R19: ONE publication's delta set. The synchronous path builds it from
 * the handle's own pending list (after = NULL: the after-image entry is read
 * from ra->offsets, exactly as before); the deferred IO worker gets an
 * IMMUTABLE copy captured on the server thread at enqueue, so it never reads
 * ra->offsets / ra->pending_* while the server keeps mutating them. Same
 * fields, same order, same bytes. */
struct region_publish_set {
	size_t n;
	const uint16_t* index;
	const uint32_t* after; /* NULL => ra->offsets[index[k]] */
	const bool* canon;
	uint32_t stamp;
};
static void region_publish_set_of(const struct region_archive* ra,
								  struct region_publish_set* set) {
	set->n = ra->pending_count;
	set->index = ra->pending_index;
	set->after = NULL;
	set->canon = ra->pending_canon;
	set->stamp = ra->publish_stamp;
}
static uint32_t region_publish_set_after(const struct region_archive* ra,
										 const struct region_publish_set* set,
										 size_t k) {
	return set->after ? set->after[k] : ra->offsets[set->index[k]];
}
static size_t region_pending_sectors(const struct region_publish_set* set,
									 uint32_t out[REGION_HEADER_SECTORS]) {
	size_t n = 0;
	for(size_t k = 0; k < set->n; k++)
		region_sectors_insert(
			out, &n, (uint32_t)(set->index[k] * 4 / REGION_INDEX_SECTOR));
	for(size_t k = 0; k < set->n; k++)
		region_sectors_insert(out, &n, REGION_STAMP_SECTOR(set->index[k]));
	return n;
}
/* The before- and after-image of ONE header sector. The before-image is READ
 * FROM DISK rather than re-encoded from ra->offsets: OPEN may suppress a
 * recoverable torn entry in memory only (region_salvage_slot with persist=false
 * deliberately leaves the claim on disk so an external recovery can still find
 * the payload), so a memory-built image would silently ZERO those entries in
 * the header -- a change to bytes at rest, i.e. not T1. Called twice per sector
 * per publication (once to journal it, once to write it); both calls read the
 * same untouched sector, because no sector is written until every sector is
 * journalled. Two 512-byte buffered reads are not the cost that mattered -- the
 * fsyncs and the directory churn were. */
static bool region_sector_images(struct region_archive* ra,
								 const struct region_publish_set* set,
								 uint32_t sector, uint8_t* before,
								 uint8_t* after) {
	if(fseek(ra->file, (long)sector * REGION_INDEX_SECTOR, SEEK_SET)
	   || fread(before, 1, REGION_INDEX_SECTOR, ra->file) != REGION_INDEX_SECTOR)
		return false;
	memcpy(after, before, REGION_INDEX_SECTOR);
	/* A TIMESTAMP sector. The AFTER-image carries this publication's stamp for
	 * every slot of the batch that lives in it, with bit 31 set exactly for the
	 * slots whose incoming record is canonical. The BEFORE-image is the live
	 * sector with one edit: bit 31 is CLEARED for every batch slot whose
	 * incoming record is NOT canonical, so restoring it can never re-assert a
	 * flag over a record that is being replaced by a non-canonical one. Slots
	 * this batch does not touch -- the other neighbours in the sector -- appear
	 * verbatim in both images, so a tear is repaired to exactly what they said.
	 * See THE CANONICAL FLAG'S DURABILITY. */
	if(sector >= REGION_INDEX_SECTORS) {
		for(size_t k = 0; k < set->n; k++) {
			size_t index = set->index[k];
			if(REGION_STAMP_SECTOR(index) != sector)
				continue;
			size_t at = ((size_t)REGION_SIZE * REGION_SIZE + index) * 4
				% REGION_INDEX_SECTOR;
			if(!set->canon[k])
				before[at] = (uint8_t)(before[at] & 0x7Fu);
			conv_native_u32(set->stamp | (set->canon[k] ? REGION_CANON_BIT : 0),
							after + at);
		}
		return true;
	}
	for(size_t k = 0; k < set->n; k++) {
		size_t index = set->index[k];
		if((uint32_t)(index * 4 / REGION_INDEX_SECTOR) != sector)
			continue;
		conv_native_u32(region_publish_set_after(ra, set, k),
						after + index * 4 % REGION_INDEX_SECTOR);
	}
	return true;
}
/* Journal EVERY sector this batch touches in ONE record, then rename it into
 * place. Round 1 paid a create + fsync + rename + sector write + fsync + remove
 * PER SECTOR; a far walk evicts a spread of chunk rows and a 512-byte header
 * sector covers only 4 chunk-z rows of a region, so one batch routinely touched
 * several -- which is why batching bought far less than the writes-per-batch
 * ratio suggested. One record makes the journal cost per BATCH, not per sector:
 * 3 fsyncs for the whole publication (payload barrier, journal, sectors)
 * however many sectors flip.
 *
 * The ordering invariant is unchanged, and is what makes this legal: the
 * journal carrying the before-image of EVERY sector is durable before the FIRST
 * of those sectors is touched. */
static bool region_publish_journal(struct region_archive* ra,
								   const struct region_publish_set* set,
								   const uint32_t* sectors, size_t n) {
	assert(n >= 1 && n <= REGION_HEADER_SECTORS);
	/* Opened LAZILY, on the first publication of the handle: a region opened
	 * only to stream chunks in (the common case on a far walk, where the LRU
	 * churns read-mostly handles) then pays nothing at all, and a writing
	 * handle pays one create + one fsync for its whole lifetime instead of
	 * v2's create + rename + remove per publication. */
	if(!ra->journal && !region_journal_open(ra))
		return false;
	FILE* j = ra->journal;
	/* u32 seq, one per publication: ~360 publications per six-minute far walk,
	 * so it cannot wrap in a real session. Handled anyway rather than left as
	 * an unstated assumption -- a wrapped seq would stop being NEWER than
	 * published_seq and the gate would start ignoring live records. The reset
	 * is fsynced before the record that follows it, exactly like the open-time
	 * one, so the gate is never armed against a record it cannot see. */
	if(ra->journal_seq == UINT32_MAX) {
		if(!region_journal_write_head(j, 0, true) || !region_durable(j))
			return false;
		ra->journal_seq = 1;
		ra->journal_record = 0;
		ra->journal_published = 0;
	}
	uint32_t seq = ra->journal_seq;
	uint8_t head[REGION_JOURNAL_REC_HEAD];
	uint8_t before[REGION_INDEX_SECTOR], after[REGION_INDEX_SECTOR];
	memcpy(head, "CWRC", 4);
	conv_native_u32((uint32_t)n, head + 4);
	conv_native_u32(seq, head + 8);
	bool ok = !fseek(j, REGION_JOURNAL_HEAD, SEEK_SET)
		&& fwrite(head, 1, sizeof(head), j) == sizeof(head);
	uint32_t sum = (uint32_t)crc32(0, head, sizeof(head));
	for(size_t i = 0; ok && i < n; i++) {
		uint8_t tag[4];
		conv_native_u32(sectors[i], tag);
		ok = region_sector_images(ra, set, sectors[i], before, after)
			&& fwrite(tag, 1, sizeof(tag), j) == sizeof(tag)
			&& fwrite(before, 1, sizeof(before), j) == sizeof(before)
			&& fwrite(after, 1, sizeof(after), j) == sizeof(after);
		if(ok) {
			sum = (uint32_t)crc32(sum, tag, sizeof(tag));
			sum = (uint32_t)crc32(sum, before, sizeof(before));
			sum = (uint32_t)crc32(sum, after, sizeof(after));
		}
	}
	if(ok) {
		uint8_t tail[4];
		conv_native_u32(sum, tail);
		ok = fwrite(tail, 1, sizeof(tail), j) == sizeof(tail)
			&& region_durable(j);
	}
	/* No create, no rename, no remove, and no region_durable(ra->file): the
	 * region file has not been written since the batch payload barrier. */
	if(ok) {
		ra->journal_record = seq;
		ra->journal_seq = seq + 1;
		journal_stat(3, 1);
		REGION_TRACE(RT_JOURNAL, ra, seq, sum);
	} else {
		/* A half-written record must not outlive the failure: it would be
		 * refused by the crc anyway, but declaring it absent is cheaper and
		 * removes the only case where the gate has to trust a torn seq. */
		region_journal_write_head(j, ra->journal_published, true);
		clearerr(j);
	}
	return ok;
}
/* Flip every journalled sector, then ONE fsync for all of them. Reached only
 * after region_publish_journal renamed the record into place, so a power cut
 * anywhere inside this function is repaired by region_index_recover. */
static bool region_publish_sectors(struct region_archive* ra,
								   const struct region_publish_set* set,
								   const uint32_t* sectors, size_t n) {
	uint8_t before[REGION_INDEX_SECTOR], after[REGION_INDEX_SECTOR];
	for(size_t i = 0; i < n; i++) {
		if(!region_sector_images(ra, set, sectors[i], before, after)
		   || fseek(ra->file, (long)sectors[i] * REGION_INDEX_SECTOR, SEEK_SET)
		   || fwrite(after, REGION_INDEX_SECTOR, 1, ra->file) != 1)
			return false;
	}
	if(!region_durable(ra->file))
		return false;
	journal_stat(2, (uint32_t)n);
	REGION_TRACE(RT_SECTORS, ra, n, sectors[0]);
	return true;
}
/* Abandon the batch's unpublished deltas: the ON-DISK index still names each
 * pending chunk's old payload, so the in-memory mirror must go back to it too.
 * The new payloads stay on disk as unreferenced sectors, which the next
 * rebuild_occupied_list reclaims as free space -- exactly what a rolled-back
 * copy-on-write write has always left behind. */
static void region_pending_rollback(struct region_archive* ra) {
	for(size_t k = 0; k < ra->pending_count; k++)
		region_offset_store(ra, ra->pending_index[k], ra->pending_old[k]);
	ra->pending_count = 0;
}
void region_archive_batch_begin(struct region_archive* ra) {
	assert(ra);
	/* The helper may still be inside the PREVIOUS batch of this handle. Wait
	 * without consuming its failure latch -- batch_end is the barrier that
	 * reports it, exactly as it reported an inline publication failure. */
	(void)region_io_wait(ra, false);
	/* G9 R19: deferred mode never waits here -- that wait (the previous
	 * window's publications, one tick after they were requested) is the
	 * server-thread stall this mode removes. Take whatever has completed. */
	rio_reconcile(ra);
	ra->batch_open = true;
}
static bool region_archive_batch_end_impl(struct region_archive* ra,
										  bool allow_async) {
	assert(ra);
	/* Consume any failure the helper latched on the PREVIOUS batch of this
	 * handle here: this is the seam that reported an inline publication
	 * failure before round 5, so the report lands in the same place, at worst
	 * one batch window (40 ticks) later. */
	bool prior_ok = region_io_wait(ra, true);
	/* M3: this seam also SURFACES a sticky publication failure (from either
	 * thread) and clears the refusal, so the publication below is the retry. */
	rio_reconcile(ra);
	if(!region_publish_block_consume(ra))
		prior_ok = false;
	ra->batch_open = false;
	/* G9 R19: deferred mode queues the publication as one immutable op; its
	 * failure is reported at the next barrier, like the helper's. */
	if(s_rio_enabled)
		return rio_publish(ra, RP_BATCH_END, true, false) && prior_ok;
	/* ROUND 5: hand the publication -- the payload fsync, the journal record
	 * and its fsync, the header-sector flip and its fsync, and the retire --
	 * to the region I/O helper thread and return. The payload bytes are
	 * already in the file and ra->offsets already names them, so nothing is
	 * copied and a read of an in-flight chunk still takes the ordinary read
	 * path to the NEW record. region_io_request declines (and we publish
	 * inline, exactly as before) when the async path is disabled, when the
	 * helper cannot be created, or when a second handle is open on this file. */
	/* CKPT-ORDER: s_undo is server-thread-only; flush the undo journal here
	 * before handing the publication to the helper thread (which passes
	 * check_undo=false). If flushing fails, fall through to the inline path
	 * so rollback, job completion, and publish_blocked run identically. */
	if(allow_async && ra->pending_count
	   && (!s_undo_before_publish || s_undo_before_publish())
	   && region_io_request(ra)) {
		journal_stat(RP_BATCH_END, 1);
		return prior_ok;
	}
	/* Charged to REGION_COMMIT (world_us[12] / the TPS observer's
	 * nested region_commit slot) exactly like the per-chunk publication it
	 * replaces. Without this the batch's fsyncs would leave the instrumented
	 * commit path entirely and the slot would report a fake ~97% win while the
	 * work simply moved into an untimed part of the EVICT phase. The nested
	 * calls from region_archive_set_chunk (no batch open) stay inside that
	 * function's own REGION_COMMIT window; this seam is never reached from
	 * there, so there is no double counting. */
	return region_publish_pending_at(ra, RP_BATCH_END, true) && prior_ok;
}
bool region_archive_batch_end(struct region_archive* ra) {
	return region_archive_batch_end_impl(ra, true);
}
bool region_archive_batch_end_inline(struct region_archive* ra) {
	return region_archive_batch_end_impl(ra, false);
}

static bool region_archive_create_impl(struct region_archive* ra, string_t world_name,
						   w_coord_t x, w_coord_t z, enum world_dim dimension) {
	assert(ra && world_name);
	region_result(ra, REGION_RESULT_TRANSIENT, "open_resource");
	ra->dimension = dimension;
	ra->last_save_recovered = false;
	memset(ra->recovered, 0, sizeof ra->recovered);
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	/* G9 R19 test seam: CW_G9_SAVE_IO=1 runs any test binary's region IO
	 * through the deferred worker, so the existing suites double as its
	 * regression net. Read once, before the first handle. */
	{
		static bool checked;
		if(!checked) {
			checked = true;
			const char* codec = getenv("CW_G9_SAVE_ZLIB_LEVEL");
			if(codec && codec[0] >= '1' && codec[0] <= '6' && !codec[1])
				region_archive_save_zlib_level_configure(codec[0] - '0');
			const char* env = getenv("CW_G9_SAVE_IO");
			if(env && s_rio_live_n == 0)
				s_rio_enabled = !strcmp(env, "1");
		}
	}
#endif
#ifdef PLATFORM_WII
	save_path_set_world(string_get_cstr(world_name));
#endif

	ra->rb_token = 0; /* no read-back watch survives into a new instance */
	ra->offsets = malloc(sizeof(uint32_t) * REGION_SIZE * REGION_SIZE);

	if(!ra->offsets)
		return false;
	mem1_owner_acquire(MEM1_REGION, ra->offsets, sizeof(uint32_t) * REGION_SIZE * REGION_SIZE);

	/* +REGION_BATCH_MAX: while a save batch is open, rebuild_occupied_list also
	 * lists each pending chunk's OLD range (the one the disk index still names)
	 * alongside its new one, so the worst case is every live entry plus a full
	 * batch of stale ones. */
	ra->occupied_sorted = malloc(
		sizeof(uint32_t) * (REGION_SIZE * REGION_SIZE + 1 + REGION_BATCH_MAX));

	mem1_owner_acquire(MEM1_REGION, ra->occupied_sorted,
		sizeof(uint32_t) * (REGION_SIZE * REGION_SIZE + 1 + REGION_BATCH_MAX));
	if(!ra->occupied_sorted) {
		mem1_owner_release(MEM1_REGION, ra->offsets, sizeof(uint32_t) * REGION_SIZE * REGION_SIZE);
		free(ra->offsets);
		return false;
	}

	if(dimension == WORLD_DIM_OVERWORLD) {
		string_init_printf(ra->file_name, "%s/region/r.%i.%i.mcr",
						   string_get_cstr(world_name), x, z);
	} else {
		string_init_printf(ra->file_name, "%s/DIM-1/region/r.%i.%i.mcr",
						   string_get_cstr(world_name), x, z);
	}

	ra->x = x;
	ra->z = z;
	ra->rio_ordered = ra->rio_error_seen = false;
	ra->rio_errors_reconciled = 0;
	/* ROUND 5. Record the path identity BEFORE anything opens the file, then
	 * drain any publication the helper is still running against a handle on
	 * the same path (death-drop recovery over a region the world LRU holds).
	 * A fresh handle is always server-owned. */
	ra->path_hash = region_path_hash(string_get_cstr(ra->file_name));
	ra->io_state = RIO_IDLE;
	ra->io_failed = false;
	/* M3. Epoch 1 is the first batch this handle can publish. */
	ra->save_epoch = 1;
	ra->publish_blocked = false;
	/* S1. No job is joining, none is in flight, and nothing this incarnation
	 * minted has completed. `job_base` fences off every token an EARLIER
	 * handle on this region minted: those ids are all below the next one
	 * s_job_next will hand out, so save_state can tell them apart from this
	 * handle's own and refuses to answer DURABLE for them. Job id 0 is the
	 * "nothing recorded" sentinel and is never minted. */
	ra->cur_job = 0;
	ra->last_join_job = 0;
	ra->job_base = s_job_next;
	ra->job_failed_head = ra->job_failed_count = 0;
	ra->job_durable_below = 0;
	ra->job_head = 0;
	ra->job_count = 0;
	ra->job_slot = -1;
	ra->rio_head = ra->rio_tail = NULL;
	ra->rio_shadow = NULL;
	ra->rio_incomplete = 0;
	ra->rio_ops = 0;
	ra->rio_dead_seen = false;
	ra->rio_disk_dead = false;
	ra->rio_poison_job = 0;
	ra->rio_file_bytes = 0;
	ra->rio_read_bytes = 0;
	ra->rio_disk_bytes = 0;
	ra->rio_read_file = NULL;
	ra->rio_read_file_bytes = 0;
	ra->rio_spec_gen = 1;
	ra->rio_failed_gen = 0;
	region_io_drain_hash(ra->path_hash);
	ra->preserved_count = 0;
	ra->preserved_floor = 0;
	/* Before the first rebuild_occupied_list below, which walks this list. */
	ra->pending_count = 0;
	ra->batch_open = false;
	/* Canonical-record bookkeeping (round 4). The bitmap is loaded from the
	 * timestamp table once the file is open and recovered; until then, and for
	 * every handle whose open fails, "unknown" (all clear) is the answer that
	 * makes the archive read records back. next_write_canonical must be false
	 * before ANY writer reaches region_archive_commit_buffer -- only
	 * region_archive_set_chunk ever arms it. */
	memset(ra->canon, 0, sizeof(ra->canon));
	ra->next_write_canonical = false;
	/* Disarmed until region_open_register below says this handle is alone on
	 * its file; every failure path between here and there leaves it that way. */
	ra->canon_gen = 0;
	ra->canon_open_slot = SIZE_MAX;
	/* Before region_index_recover: a NULL journal is how recovery knows it is
	 * running at open time (its own read handle) rather than in session. */
	ra->journal = NULL;
	ra->journal_seq = 1;
	ra->journal_record = 0;
	ra->journal_published = 0;

	// Open with "rb+" so the same handle covers reads and chunk writes.
	// File must already exist. region_archive_create_new exclusively creates and
	// zero-fills a genuinely absent region before calling back here.
	// THE region-file fopen the io-stats fopen_n counter tracks: one per
	// region (LRU-cached across every chunk it serves), not one per chunk --
	// see region_archive_io_stats's declaration for the before/after math.
	ra->file = region_io_fopen(string_get_cstr(ra->file_name), "rb+");

	// Pin the calling thread as the owner of this region_archive;
	// see region_archive_assert_owner.
	region_archive_capture_owner_thread(ra);

	if(!ra->file) {
		mem1_owner_release(MEM1_REGION, ra->offsets, sizeof(uint32_t) * REGION_SIZE * REGION_SIZE);
		free(ra->offsets);
		mem1_owner_release(MEM1_REGION, ra->occupied_sorted,
		sizeof(uint32_t) * (REGION_SIZE * REGION_SIZE + 1 + REGION_BATCH_MAX));
		free(ra->occupied_sorted);
		string_clear(ra->file_name);
		return false;
	}

	region_result(ra, REGION_RESULT_BLOCKED, "journal_unverifiable");
	bool index_recovered = region_index_recover(ra, false);
	if(index_recovered) region_result(ra, REGION_RESULT_TRANSIENT, "header_io");
	if(!index_recovered || !region_io_fread(ra->offsets, sizeof(uint32_t) * REGION_SIZE * REGION_SIZE, 1,
			  ra->file)) {
		mem1_owner_release(MEM1_REGION, ra->offsets, sizeof(uint32_t) * REGION_SIZE * REGION_SIZE);
		free(ra->offsets);
		mem1_owner_release(MEM1_REGION, ra->occupied_sorted,
		sizeof(uint32_t) * (REGION_SIZE * REGION_SIZE + 1 + REGION_BATCH_MAX));
		free(ra->occupied_sorted);
		region_churn_fclose(ra->file);
		ra->file = NULL;
		string_clear(ra->file_name);
		return false;
	}

	// convert from big endian to native endian
	for(size_t k = 0; k < REGION_SIZE * REGION_SIZE; k++)
		ra->offsets[k] = conv_u32_native((uint8_t*)(ra->offsets + k));

	/* The canonical-record flags live in bit 31 of the per-chunk timestamp
	 * table; anything this open cannot read leaves them clear ("read it
	 * back"). Done AFTER the journal recovery above, so the bits describe the
	 * records the recovered header actually names. */
	region_canon_load(ra);

	ilist_regions_init_field(ra);

	uint32_t file_sectors;
	unsigned long file_bytes;
	region_result(ra, REGION_RESULT_OK, "open");
	bool size_ok = region_file_sector_count(ra->file, &file_sectors, &file_bytes);
	if(size_ok)
		ra->rio_read_bytes = file_bytes;
	if(!size_ok) region_result(ra, REGION_RESULT_TRANSIENT, "file_size_io");
	if(!size_ok || !rebuild_occupied_list(ra, file_sectors, file_bytes, true)) {
		region_journal_close(ra, true);
		mem1_owner_release(MEM1_REGION, ra->offsets, sizeof(uint32_t) * REGION_SIZE * REGION_SIZE);
		free(ra->offsets);
		mem1_owner_release(MEM1_REGION, ra->occupied_sorted,
		sizeof(uint32_t) * (REGION_SIZE * REGION_SIZE + 1 + REGION_BATCH_MAX));
		free(ra->occupied_sorted);
		region_churn_fclose(ra->file);
		ra->file = NULL;
		string_clear(ra->file_name);
		return false;
	}

	/* G9 R19: the allocator's file length in deferred mode (the worker owns
	 * the FILE*); a salvage above never changes the length. */
	ra->rio_file_bytes = file_bytes;
	ra->rio_read_bytes = file_bytes;
	ra->rio_disk_bytes = file_bytes;
	/* LAST, so no failure path above can leave a registration behind: claim
	 * this path in the open-region table and record the conflict generation the
	 * canonical fast path may trust. A second handle on the same file (death-
	 * drop recovery over a region the world LRU holds) disarms both. */
	ra->canon_gen = region_open_register(string_get_cstr(ra->file_name),
										 &ra->canon_open_slot);
	return true;
}

bool region_archive_create(struct region_archive* ra, string_t world_name,
	w_coord_t x, w_coord_t z, enum world_dim dimension) {
	ptime_t start = region_work_start();
	errno = 0;
	bool ok = region_archive_create_impl(ra, world_name, x, z, dimension);
	s_open_storage_refused = !ok && ra->recovery_storage_refused;
	if(s_open_storage_refused) {
		s_open_refusal_x = ra->recovery_refusal_x;
		s_open_refusal_z = ra->recovery_refusal_z;
	}
	if(!ok)
		snprintf(s_open_failure, sizeof s_open_failure, "%s: %s",
				 ra->result_reason,
				 errno ? strerror(errno) : "operation refused");
	region_path_profile_end(start);
	return ok;
}

/* Returns false when the close itself failed -- stdio can surface a deferred
 * write error only at fclose, and this was previously a `void` that dropped it.
 * That mattered because an LRU-EVICTED handle is never seen again: it is gone
 * from loaded_regions before the next server_world_sync_regions barrier runs,
 * so a checkpoint after the eviction could report success over a region whose
 * buffered writes never reached the card.
 *
 * Deliberately does NOT fsync here. An fsync on every close would hit the
 * ordinary streaming path (any traversal touching more than MAX_REGIONS regions
 * evicts constantly), forcing FAT metadata writes on a Wii SD card for no
 * durability the caller asked for. The eviction sites call region_archive_sync
 * explicitly instead, which is where the missing barrier actually was --
 * death_drop_recovery.c already follows that same sync-then-destroy shape. */
bool region_archive_destroy(struct region_archive* ra) {
	assert(ra && ra->offsets && ra->occupied_sorted);

	/* The helper holds a bare pointer to this handle while it publishes; the
	 * close below would pull ra->file out from under it. Drain first, and
	 * report a failure it latched -- this is the LRU eviction path. */
	/* G9 R19: every deferred op of this handle completes (and is reconciled)
	 * before the close; the worker holds no reference past that. */
	rio_sync_barrier_prologue(ra);
	bool ok = region_io_wait(ra, true);
	if(ra->rio_error_seen) { ok = false; ra->rio_error_seen = false; }
	if(!region_publish_block_consume(ra))
		ok = false;
	/* A handle may never be closed carrying unpublished index deltas: the
	 * payloads are on disk but nothing names them, so the batch's chunks would
	 * silently revert. Publish (and report a publish failure) before the close.
	 * On the LRU path region_archive_sync has already done this. */
	if(ra->file
	   && !(s_rio_enabled ? rio_publish(ra, RP_DESTROY, false, true)
						  : region_publish_pending_at(ra, RP_DESTROY, true)))
		ok = false;
	if(s_rio_enabled) {
		rio_sync_barrier_prologue(ra);
		assert(!ra->rio_head && !ra->rio_incomplete);
		rio_shadow_prune(ra, true);
		rio_live_remove(ra);
		if(ra->rio_dead_seen)
			ok = false;
	}
	rio_read_file_close(ra);
	if(ra->file) {
		bool close_failed = region_churn_fclose(ra->file) != 0;
		REGION_TRACE(RT_CLOSE, ra, close_failed, 0);
#ifdef CAVEWII_REGION_ARCHIVE_TEST
		/* Inject only AFTER the real close, so tests never manufacture an fd
		 * leak while exercising the caller's lost-handle policy. */
		if(region_archive_test_should_fail(REGION_ARCHIVE_TEST_FAIL_CLOSE))
			close_failed = true;
#endif
		if(close_failed)
			ok = false;
		ra->file = NULL;
	}
	/* Discards the sidecar only when nothing is left to replay, so a clean
	 * close still leaves no .idx behind (the property test_region_index_
	 * journal_equiv's assert_no_journal pins) while a handle that could not
	 * retire its record keeps it for the next open. */
	region_journal_close(ra, true);
	region_open_unregister(ra->canon_open_slot);
	ra->canon_open_slot = SIZE_MAX;
	__atomic_store_n(&ra->rb_token, 0, __ATOMIC_RELEASE);
	mem1_owner_release(MEM1_REGION, ra->offsets, sizeof(uint32_t) * REGION_SIZE * REGION_SIZE);
	free(ra->offsets);
	mem1_owner_release(MEM1_REGION, ra->occupied_sorted,
		sizeof(uint32_t) * (REGION_SIZE * REGION_SIZE + 1 + REGION_BATCH_MAX));
	free(ra->occupied_sorted);
	string_clear(ra->file_name);
	return ok;
}

// Durability barrier for the cached region FILE*. The per-write
// region_archive_flush (fflush) only reaches libfat's sector cache on the
// Wii; fsync (libfat f_sync) forces the buffered chunk data AND the FAT
// size/dirent metadata onto the card. Without it, a power cut while the LRU
// keeps the handle open discards every buffered write since the file was
// opened -- the torn-region state the 2026-07-27 cold-boot reload proof
// caught under Dolphin: full 8KB offset tables naming ~36 chunks, file size
// stuck at 12KB, every chunk unreadable on the next boot. Same fflush+fsync
// shim as death_drop_journal's file_sync.
static bool region_archive_sync_impl(struct region_archive* ra) {
	assert(ra);
	/* A durability barrier must not run past an asynchronous publication that
	 * is still in flight, and must report one that failed. */
	/* G9 R19: a durability barrier first waits for -- and reports -- every
	 * deferred op this handle already has in flight. */
	rio_sync_barrier_prologue(ra);
	bool carried = !region_io_wait(ra, true);
	if(ra->rio_error_seen) { carried = true; ra->rio_error_seen = false; }
	if(!region_publish_block_consume(ra))
		carried = true;
	if(carried)
		return false;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(region_archive_test_should_fail(REGION_ARCHIVE_TEST_FAIL_SYNC))
		return false;
#endif
	if(!ra->file)
		return true;
	if(s_rio_enabled) {
		if(ra->rio_dead_seen || !rio_publish(ra, RP_SYNC, false, true))
			return false;
		struct region_io_op* op = rio_op_alloc(RIO_OP_SYNC);
		if(!op) {
			/* No memory for the op: the worker is idle on this handle (the
			 * publication above was a barrier), so fsync here. */
			rio_wait_handle(ra);
			rio_disk_lock();
			bool durable = region_durable(ra->file);
			if(durable)
				REGION_TRACE(RT_SYNC_REGION, ra, 1, 0);
			rio_disk_unlock();
			return durable;
		}
		__atomic_fetch_add(&s_rio_stats[3], 1u, __ATOMIC_RELAXED);
		rio_enqueue(ra, op);
		rio_wait_op(op);
		bool durable
			= __atomic_load_n(&op->state, __ATOMIC_ACQUIRE) == RIO_OP_OK;
		rio_reconcile(ra);
		rio_read_file_close(ra);
		return durable && !ra->rio_dead_seen;
	}
	/* A durability barrier that left a save batch unpublished would certify
	 * data the on-disk index does not name. Publish first (this is also the
	 * LRU-eviction path in server_world_chunk_region), then fsync. */
	if(!region_publish_pending_at(ra, RP_SYNC, true))
		return false;
	if(!ra->file)
		return false;
	bool durable = region_durable(ra->file);
	if(durable)
		REGION_TRACE(RT_SYNC_REGION, ra, 1, 0);
	return durable;
}

static bool region_archive_sync_uw_impl(struct region_archive* ra) {
	tps_note(region_tps_observe, TPS_ENTER, TPS_REGION_SYNC);
	ptime_t start = region_work_start();
	bool ok = region_archive_sync_impl(ra);
	region_work_end(5, start);
	tps_note(region_tps_observe, TPS_LEAVE, TPS_REGION_SYNC);
	return ok;
}

bool region_archive_sync(struct region_archive* ra) {
	unsigned uw_previous = hw_update_span_enter(HW_US_REGION_SYNC);
	bool uw_result = region_archive_sync_uw_impl(ra);
	hw_update_span_leave(uw_previous);
	return uw_result;
}

bool region_archive_contains(struct region_archive* ra, w_coord_t x,
							 w_coord_t z, bool* chunk_exists) {
	assert(ra && chunk_exists);
	/* H1 (round-5 fix round). THE COORDINATE CHECK COMES FIRST, and it must.
	 * server_world_chunk_region probes EVERY resident handle with this
	 * function to find the one that owns a chunk, so all but one of those
	 * probes is a mismatch -- and a mismatch is answered entirely from ra->x
	 * and ra->z, which the helper never touches. Waiting before the check made
	 * a chunk load for region A block on region B's RUNNING publication: the
	 * exact cross-region stall this round exists to remove, and invisible on
	 * PC where the fsyncs behind it are nearly free.
	 *
	 * Below the check the wait is REQUIRED and stays: the answer is read out
	 * of ra->offsets[], which region_pending_rollback rewrites on the helper
	 * thread when a publication fails. Every read entry point funnels through
	 * here (get_block_ids, get_block_ids_metadata, the residency probe), and
	 * only the server thread ever enqueues, so once this returns the handle
	 * stays server-owned for the rest of the call chain. */
	if(CHUNK_REGION_COORD(x) != ra->x || CHUNK_REGION_COORD(z) != ra->z) {
		*chunk_exists = false;
		return false;
	}

	(void)region_io_wait(ra, false);

	int rx = x & (REGION_SIZE - 1);
	int rz = z & (REGION_SIZE - 1);

	uint32_t offset = ra->offsets[rx + rz * REGION_SIZE] >> 8;
	uint32_t sectors = ra->offsets[rx + rz * REGION_SIZE] & 0xFF;

	*chunk_exists = CHUNK_EXISTS(offset, sectors);
	return true;
}

/* Read one on-disk chunk record -- the 4-byte big-endian "length" field, the
 * 1-byte compression-type marker, and the compressed payload -- in a SINGLE
 * fread spanning the record's allocated sector range, then parse the header
 * out of the buffer already sitting in memory.
 *
 * T1 (2026-08-24 Wii-only world-load-stall investigation,
 * docs/resource_lessons_review_2026-08-24.md section (b)): replaces the
 * historical fseek + fread(length) + fread(type) + fread(payload) shape --
 * THREE fread calls after the seek -- with fseek + ONE fread. Not one
 * decoded byte changes: `sectors` (and therefore the allocation size) comes
 * from the same cached offset-table entry the old code used to size its
 * `malloc(length - 1)`, so this is strictly an I/O-shape change.
 *
 * Equivalence argument (see test_region_multichunk_read_equiv.c and the
 * existing test_region_archive_safety.c partial-tail/salvage coverage,
 * which already exercises this function through every offset/sector/
 * truncation configuration the old three-read version had to handle):
 * this fread never requests more than `sectors * REGION_SECTOR_SIZE` bytes,
 * so `got` (the actual byte count read) can never exceed the old code's
 * `allocation_bytes`. Requiring `length <= got - 4` is therefore AT LEAST
 * as strict as the old `length <= allocation_bytes - 4` bound in the common
 * (fully-present) case where got == allocation_bytes, and it is the exact
 * "are 4+length bytes physically present" test the old code enforced
 * implicitly by letting each chained fread fail on real EOF -- including
 * the validated PARTIAL-TAIL case (region_partial_record_complete degrades
 * the *padding* requirement at OPEN time, not the record itself; see
 * rebuild_occupied_list), where the physical file can be shorter than the
 * full sector allocation and this byte-count fread simply returns fewer
 * bytes rather than failing outright.
 *
 * On success *out_buf owns `got` bytes (caller frees), *out_buf + 5 is the
 * compressed payload for exactly (*out_len - 1) bytes, and *out_type is the
 * compression-wrapper byte. False on any framing/read failure -- identical
 * rejection conditions to the pre-refactor per-field reads. */
static bool region_read_record(FILE* f, uint32_t offset, uint32_t sectors,
							   uint8_t** out_buf, uint32_t* out_len,
							   uint8_t* out_type, enum region_archive_result* result) {
	if(result) *result = REGION_RESULT_TRANSIENT;
	assert(f && out_buf && out_len && out_type);
	*out_buf = NULL;
	if(sectors == 0 || offset > (uint32_t)(LONG_MAX / REGION_SECTOR_SIZE))
		return false;
	size_t alloc_bytes = (size_t)sectors * REGION_SECTOR_SIZE;
	if(alloc_bytes < 5) // no room for even the 5-byte header
		return false;

	uint8_t* buf = malloc(alloc_bytes);
	if(!buf) {
		errno = NBT_EMEM;
		return false;
	}

	clearerr(f);
	if(fseek(f, (long)offset * REGION_SECTOR_SIZE, SEEK_SET) != 0) {
		free(buf);
		return false;
	}

	// Byte-count fread (size=1): a short read (the partial-tail case above)
	// returns fewer bytes rather than failing the whole call, so the length
	// check below can tell "truncated" from "malformed" using the real
	// byte count instead of the nominal allocation.
	size_t got = region_io_fread(buf, 1, alloc_bytes, f);
	if(ferror(f)) { free(buf); return false; }
	if(got < 5) {
		if(result && feof(f)) *result = REGION_RESULT_CORRUPT;
		free(buf);
		return false;
	}

	uint32_t length = conv_u32_native(buf);
	uint8_t type = buf[4];
	bool invalid_frame = length < 2 || (type != 1 && type != 2)
		|| (size_t)length > alloc_bytes - 4;
	if(invalid_frame || (size_t)length > got - 4) {
		/* A short read is content damage only at confirmed EOF. */
		if(result) *result = invalid_frame || feof(f)
			? REGION_RESULT_CORRUPT : REGION_RESULT_TRANSIENT;
		free(buf);
		return false;
	}

	if(result) *result = REGION_RESULT_OK;
	*out_buf = buf;
	*out_len = length;
	*out_type = type;
	return true;
}

static nbt_node* region_record_parse(const uint8_t* record, uint32_t length,
	uint8_t type, w_coord_t x, w_coord_t z, bool retain_root,
	struct buffer* image, enum region_archive_result* result);
static nbt_node* region_archive_read_chunk_nbt_ex(
	struct region_archive* ra, w_coord_t x, w_coord_t z, bool retain_root,
	struct buffer* image, struct buffer* out_framed, uint32_t* out_value) {
	assert(ra);
	if(out_framed)
		*out_framed = BUFFER_INIT;
	if(out_value)
		*out_value = 0;
	region_archive_assert_owner(ra);
	region_result(ra, REGION_RESULT_TRANSIENT, "record_io");
	bool chunk_exists = false;
	if(!region_archive_contains(ra, x, z, &chunk_exists)) return NULL;
	if(!chunk_exists) {
		region_result(ra, REGION_RESULT_ABSENT, "absent");
		return NULL;
	}
	if(region_recovery_fault(3) || region_recovery_fault(4)) return NULL;

	int rx = x & (REGION_SIZE - 1);
	int rz = z & (REGION_SIZE - 1);
	uint32_t entry_val = ra->offsets[rx + rz * REGION_SIZE];
	uint32_t offset = entry_val >> 8;
	uint32_t sectors = entry_val & 0xFF;
	if(out_value)
		*out_value = entry_val;
	if(!ra->file)
		return NULL;

	uint8_t* record = NULL;
	size_t record_bytes = (size_t)sectors * REGION_SECTOR_SIZE;
	uint32_t length = 0;
	uint8_t type = 0;
	tps_note(region_tps_observe, TPS_ENTER, TPS_REGION_READ);
	ptime_t read_start = region_work_start();
	bool read_ok;
	/* G9 R19 READ-AFTER-WRITE: a record still queued for the worker is served
	 * from its immutable bytes -- exactly what the file will hold, framed the
	 * same way file_overwrite_chunk frames it. */
	const struct region_io_op* queued = s_rio_enabled
		? rio_find_write(ra, ra->offsets[rx + rz * REGION_SIZE])
		: NULL;
	const bool served = !queued && s_served_record.armed
		&& s_served_record.path_hash == ra->path_hash
		&& s_served_record.x == x && s_served_record.z == z
		&& s_served_record.len >= 5
		&& (size_t)conv_u32_native((uint8_t*)s_served_record.record) + 4
			== s_served_record.len;
	if(served) {
		/* MAPFILL S2 r3: the IO worker already read this framed record off
		 * the tick (region_archive_map_snapshot keep_record); decode that
		 * copy. A queued newer publication above still wins. */
		s_served_records++;
		record_bytes = s_served_record.len;
		record = malloc(s_served_record.len);
		read_ok = record != NULL;
		if(read_ok) {
			memcpy(record, s_served_record.record, s_served_record.len);
			length = conv_u32_native(record);
			type = record[4];
		} else {
			errno = NBT_EMEM;
		}
	} else if(queued) {
		__atomic_fetch_add(&s_rio_stats[10], 1u, __ATOMIC_RELAXED);
		record_bytes = queued->data.len + 5;
		record = malloc(queued->data.len + 5);
		read_ok = record != NULL;
		if(read_ok) {
			conv_native_u32((uint32_t)queued->data.len + 1, record);
			record[4] = 2;
			memcpy(record + 5, queued->data.data, queued->data.len);
			length = (uint32_t)queued->data.len + 1;
			type = 2;
		} else {
			errno = NBT_EMEM;
		}
	} else {
		FILE* file = rio_record_file(ra, offset,
			(size_t)sectors * REGION_SECTOR_SIZE);
		read_ok = file && region_read_record(file, offset, sectors, &record,
									 &length, &type, &ra->result);
		if(!rio_record_file_close(ra, file)) {
			region_result(ra, REGION_RESULT_TRANSIENT, "record_close");
			read_ok = false;
		}
		if(!read_ok) {
			free(record);
			record = NULL;
		}
	}
	region_work_end(0, read_start);
	tps_note(region_tps_observe, TPS_LEAVE, TPS_REGION_READ);
	if(!read_ok) {
		if(ra->result == REGION_RESULT_CORRUPT) ra->result_reason = "record_framing";
		return NULL;
	}
	errno = NBT_OK;
	enum region_archive_result parse_result;
	/* Counts only buffers admitted to decode (including parse failures), not
	 * failed framing/IO or buffers exported to the checkpoint caller. */
	mem1_churn_acquire(MEM1_CHURN_RECORD, record, record_bytes);
	nbt_node* chunk = region_record_parse(record, length, type, x, z, retain_root, image, &parse_result);
	int parse_error = errno; /* capture before free/cleanup */
	mem1_churn_release(MEM1_CHURN_RECORD, record);
	if(chunk && out_framed && length >= 2 && (size_t)length + 4 <= record_bytes) {
		*out_framed = (struct buffer){record, (size_t)length + 4, record_bytes, 0};
		record = NULL;
	}
	free(record);
	if(chunk) region_result(ra, REGION_RESULT_OK, "decoded");
	else region_result(ra, parse_result, "record_parse");
	errno = parse_error;
	return chunk;
}

static nbt_node* region_archive_read_chunk_nbt(
	struct region_archive* ra, w_coord_t x, w_coord_t z, bool retain_root,
	struct buffer* image) {
	return region_archive_read_chunk_nbt_ex(ra, x, z, retain_root, image, NULL, NULL);
}

/* The decode half of region_archive_read_chunk_nbt, shared verbatim with the
 * IMP-MIGRATE-FAST survey (which serves the same framed record bytes from a
 * sequential window instead of a per-record seek). `record` is the framed
 * record (4-byte length, type byte, payload) already validated by
 * region_read_record's framing checks; the caller keeps ownership. */
static nbt_node* region_record_parse(const uint8_t* record, uint32_t length,
	uint8_t type, w_coord_t x, w_coord_t z, bool retain_root,
	struct buffer* image, enum region_archive_result* result) {
	if(result) *result = REGION_RESULT_CORRUPT;
	const uint8_t* compressed = record + 5;
	size_t compressed_len = length - 1;

	/* The MCR compression byte selects the wrapper; do not auto-detect a
	 * mislabeled payload.  cNBT's parser supports both wrappers but otherwise
	 * deliberately auto-detects them. */
	bool wrapper_matches = compressed_len >= 2;
	if(wrapper_matches && type == 1)
		wrapper_matches = compressed[0] == 0x1F && compressed[1] == 0x8B;
	else if(wrapper_matches) {
		uint16_t zlib_header = ((uint16_t)compressed[0] << 8) | compressed[1];
		wrapper_matches = (compressed[0] & 0x0F) == Z_DEFLATED
			&& (compressed[0] >> 4) <= 7 && zlib_header % 31 == 0;
	}
	if(!wrapper_matches) {
		errno = NBT_EZ;
		return NULL;
	}
	tps_note(region_tps_observe, TPS_ENTER, TPS_REGION_PARSE);
	ptime_t parse_start = region_work_start();
	/* Only write preflight/migration needs a full original root image.
	 * Ordinary world loads keep item images without this MEM2 duplicate. */
	nbt_node* chunk = image
		? nbt_parse_compressed_borrowed(compressed, compressed_len, image)
		: retain_root ? nbt_parse_compressed_retained(compressed, compressed_len)
		: nbt_parse_compressed(compressed, compressed_len);
	int parse_error = errno;
	region_work_end(1, parse_start);
	tps_note(region_tps_observe, TPS_LEAVE, TPS_REGION_PARSE);
	if(!chunk) {
		if(result && parse_error != NBT_ERR && parse_error != NBT_EZ)
			*result = REGION_RESULT_TRANSIENT;
		errno = parse_error;
		return NULL;
	}

	/* Beta McRegionChunkLoader.loadChunk:17-24 rejects missing Level/Blocks.
	 * Other schema/coordinate disagreements remain blocked (Beta relocates). */
	if(!nbt_find_by_path(chunk, ".Level") || !nbt_find_by_path(chunk, ".Level.Blocks")) {
		nbt_free(chunk); errno = NBT_ERR; return NULL;
	}
	nbt_node* n_x = nbt_find_by_path(chunk, ".Level.xPos");
	nbt_node* n_z = nbt_find_by_path(chunk, ".Level.zPos");
	if(!n_x || !n_z || n_x->type != TAG_INT || n_z->type != TAG_INT
	   || n_x->payload.tag_int != x || n_z->payload.tag_int != z) {
		nbt_free(chunk);
		errno = NBT_ERR; /* retain the public schema error, never signal absence */
		if(result) *result = REGION_RESULT_BLOCKED;
		return NULL;
	}
	if(result) *result = REGION_RESULT_OK;
	return chunk;
}

/*
 * Portal searches only need the 32 KiB Blocks array.  Loading a complete cNBT
 * tree here used to allocate the compressed record, the entire decompressed
 * chunk, and one heap node per tag before immediately throwing almost all of it
 * away.  Apart from being wasteful, doing that for every candidate chunk is a
 * real-Wii MEM1 exhaustion path.
 *
 * Keep this reader deliberately separate from region_archive_get_chunk(): it
 * streams and validates the NBT record with two 1 KiB windows, copies only the
 * requested Blocks payload, and never deserializes Entities or TileEntities.
 */
#define REGION_BLOCK_READER_IO_BYTES 1024u
#define REGION_BLOCK_READER_MAX_OUTPUT (8u * 1024u * 1024u)
#define REGION_BLOCK_READER_MAX_DEPTH 64u
#define REGION_BLOCK_READER_MAX_NODES 131072u

struct region_block_reader {
	FILE* file;
	const uint8_t* memory;
	int map_fd;
	bool map_io;
	z_stream inflate;
	uint8_t compressed[REGION_BLOCK_READER_IO_BYTES];
	uint8_t decompressed[REGION_BLOCK_READER_IO_BYTES];
	size_t compressed_remaining;
	size_t decompressed_pos;
	size_t decompressed_len;
	size_t total_output;
	size_t nodes;
	bool initialized;
	bool stream_end;
	bool failed;
};

enum region_block_name {
	REGION_BLOCK_NAME_OTHER,
	REGION_BLOCK_NAME_LEVEL,
	REGION_BLOCK_NAME_X_POS,
	REGION_BLOCK_NAME_Z_POS,
	REGION_BLOCK_NAME_BLOCKS,
	REGION_BLOCK_NAME_DATA,
	REGION_BLOCK_NAME_HEIGHTMAP,
};

enum region_block_context {
	REGION_BLOCK_CONTEXT_ROOT,
	REGION_BLOCK_CONTEXT_LEVEL,
	REGION_BLOCK_CONTEXT_OTHER,
};

struct region_block_capture {
	uint8_t* ids;
	uint8_t* metadata;
	uint8_t* heights;
	int32_t x;
	int32_t z;
	bool level_seen;
	bool level_valid;
	bool x_seen;
	bool x_valid;
	bool z_seen;
	bool z_valid;
	bool blocks_seen;
	bool blocks_valid;
	bool data_seen;
	bool data_valid;
	bool heights_seen;
	bool heights_valid;
};

static voidpf region_block_zalloc(voidpf opaque, uInt items, uInt size) {
	(void)opaque;
	if(size != 0 && items > SIZE_MAX / size)
		return Z_NULL;
	/* zlib's fixed inflate state/window belongs in MEM2 too.  The query's only
	 * MEM1 storage is this function's small stack parser state. */
	void* p = mem2_alloc_tagged((size_t)items * size, MEM2_T_REGION);
	mem1_churn_diag_acquire(MEM1_CHURN_ZLIB, p, (size_t)items * size);
	return p;
}

static void region_block_zfree(voidpf opaque, voidpf address) {
	(void)opaque;
	mem1_churn_diag_release(MEM1_CHURN_ZLIB, address);
	mem2_free(address);
}

static bool region_block_reader_refill(struct region_block_reader* reader) {
	assert(reader);
	if(reader->decompressed_pos < reader->decompressed_len)
		return true;
	reader->decompressed_pos = 0;
	reader->decompressed_len = 0;

	while(!reader->stream_end && !reader->failed) {
		if(reader->inflate.avail_in == 0 && reader->compressed_remaining > 0) {
			size_t amount = reader->compressed_remaining;
			if(amount > sizeof(reader->compressed))
				amount = sizeof(reader->compressed);
			// Counted for io-stats completeness (region_archive_io_stats):
			// this reader's bounded 1KB streaming window is intentionally
			// NOT coalesced -- see region_archive_stream_block_ids's header
			// comment -- but its reads still belong in the global fread/
			// bytes-read totals so the counter answers "how much region I/O
			// did this session do", not just the coalesced-record subset.
			bool read_ok;
			if(reader->memory) {
				memcpy(reader->compressed, reader->memory, amount);
				reader->memory += amount;
				read_ok = true;
			} else if(reader->map_io) {
				read_ok = read(reader->map_fd, reader->compressed, amount)
					== (int)amount;
			} else {
				read_ok = region_io_fread(reader->compressed, amount, 1,
					reader->file) == 1;
			}
			if(!read_ok) {
				reader->failed = true;
				break;
			}
			reader->compressed_remaining -= amount;
			reader->inflate.next_in = reader->compressed;
			reader->inflate.avail_in = (uInt)amount;
		}

		reader->inflate.next_out = reader->decompressed;
		reader->inflate.avail_out = (uInt)sizeof(reader->decompressed);
		uInt input_before = reader->inflate.avail_in;
		int result = inflate(&reader->inflate, Z_NO_FLUSH);
		size_t produced
			= sizeof(reader->decompressed) - reader->inflate.avail_out;
		if(produced > REGION_BLOCK_READER_MAX_OUTPUT - reader->total_output) {
			reader->failed = true;
			break;
		}
		reader->total_output += produced;
		reader->decompressed_len = produced;

		if(result == Z_STREAM_END)
			reader->stream_end = true;
		else if(result != Z_OK) {
			reader->failed = true;
			break;
		}

		if(produced > 0)
			return true;
		if(reader->stream_end)
			break;
		if(reader->inflate.avail_in == 0
		   && reader->compressed_remaining == 0) {
			reader->failed = true;
			break;
		}
		if(input_before == reader->inflate.avail_in) {
			/* No input consumed and no output produced: never spin on bad data. */
			reader->failed = true;
			break;
		}
	}

	return false;
}

static bool region_block_reader_read(struct region_block_reader* reader,
									 void* output, size_t length) {
	assert(reader && (output || length == 0));
	uint8_t* out = output;
	while(length > 0) {
		if(!region_block_reader_refill(reader))
			return false;
		size_t amount = reader->decompressed_len - reader->decompressed_pos;
		if(amount > length)
			amount = length;
		memcpy(out, reader->decompressed + reader->decompressed_pos, amount);
		reader->decompressed_pos += amount;
		out += amount;
		length -= amount;
	}
	return true;
}

static bool region_block_reader_skip(struct region_block_reader* reader,
									 size_t length) {
	assert(reader);
	while(length > 0) {
		if(!region_block_reader_refill(reader))
			return false;
		size_t amount = reader->decompressed_len - reader->decompressed_pos;
		if(amount > length)
			amount = length;
		reader->decompressed_pos += amount;
		length -= amount;
	}
	return true;
}

static bool region_block_reader_u8(struct region_block_reader* reader,
								   uint8_t* value) {
	return region_block_reader_read(reader, value, sizeof(*value));
}

static bool region_block_reader_u16(struct region_block_reader* reader,
									uint16_t* value) {
	uint8_t bytes[2];
	if(!region_block_reader_read(reader, bytes, sizeof(bytes)))
		return false;
	*value = ((uint16_t)bytes[0] << 8) | (uint16_t)bytes[1];
	return true;
}

static bool region_block_reader_u32(struct region_block_reader* reader,
									uint32_t* value) {
	uint8_t bytes[4];
	if(!region_block_reader_read(reader, bytes, sizeof(bytes)))
		return false;
	*value = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16)
		| ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
	return true;
}

static int32_t region_block_signed_u32(uint32_t value) {
	if(value <= INT32_MAX)
		return (int32_t)value;
	return -1 - (int32_t)(UINT32_MAX - value);
}

static bool region_block_reader_name(struct region_block_reader* reader,
									 enum region_block_context context,
									 enum region_block_name* result) {
	assert(reader && result);
	uint16_t length;
	if(!region_block_reader_u16(reader, &length))
		return false;
	/* Match cNBT's existing signed-short string bound so this query never
	 * accepts a record the authoritative full chunk loader would reject. */
	if(length > INT16_MAX)
		return false;
	uint8_t small_name[9] = {0};
	for(size_t k = 0; k < length; k++) {
		uint8_t byte;
		if(!region_block_reader_u8(reader, &byte))
			return false;
		if(k < sizeof(small_name))
			small_name[k] = byte;
	}

	*result = REGION_BLOCK_NAME_OTHER;
	if(context == REGION_BLOCK_CONTEXT_ROOT && length == 5
	   && memcmp(small_name, "Level", 5) == 0)
		*result = REGION_BLOCK_NAME_LEVEL;
	else if(context == REGION_BLOCK_CONTEXT_LEVEL && length == 4
			&& memcmp(small_name, "xPos", 4) == 0)
		*result = REGION_BLOCK_NAME_X_POS;
	else if(context == REGION_BLOCK_CONTEXT_LEVEL && length == 4
			&& memcmp(small_name, "zPos", 4) == 0)
		*result = REGION_BLOCK_NAME_Z_POS;
	else if(context == REGION_BLOCK_CONTEXT_LEVEL && length == 6
			&& memcmp(small_name, "Blocks", 6) == 0)
		*result = REGION_BLOCK_NAME_BLOCKS;
	else if(context == REGION_BLOCK_CONTEXT_LEVEL && length == 4
			&& memcmp(small_name, "Data", 4) == 0)
		*result = REGION_BLOCK_NAME_DATA;
	else if(context == REGION_BLOCK_CONTEXT_LEVEL && length == 9
			&& memcmp(small_name, "HeightMap", 9) == 0)
		*result = REGION_BLOCK_NAME_HEIGHTMAP;
	return true;
}

static bool region_block_reader_empty_root_name(
	struct region_block_reader* reader) {
	uint16_t length;
	return region_block_reader_u16(reader, &length) && length == 0;
}

static bool region_block_parse_payload(struct region_block_reader* reader,
									   uint8_t type,
									   enum region_block_context context,
									   struct region_block_capture* capture,
									   unsigned depth);

static bool region_block_parse_compound(struct region_block_reader* reader,
										 enum region_block_context context,
										 struct region_block_capture* capture,
										 unsigned depth) {
	if(depth > REGION_BLOCK_READER_MAX_DEPTH)
		return false;
	for(;;) {
		uint8_t type;
		if(!region_block_reader_u8(reader, &type))
			return false;
		if(type == TAG_INVALID)
			return true;
		if(type > TAG_LONG_ARRAY
		   || reader->nodes >= REGION_BLOCK_READER_MAX_NODES)
			return false;
		reader->nodes++;

		enum region_block_name name;
		if(!region_block_reader_name(reader, context, &name))
			return false;

		if(context == REGION_BLOCK_CONTEXT_ROOT
		   && name == REGION_BLOCK_NAME_LEVEL && !capture->level_seen) {
			capture->level_seen = true;
			capture->level_valid = type == TAG_COMPOUND;
			if(type == TAG_COMPOUND) {
				if(!region_block_parse_compound(reader,
					   REGION_BLOCK_CONTEXT_LEVEL, capture, depth + 1))
					return false;
				continue;
			}
		} else if(context == REGION_BLOCK_CONTEXT_LEVEL
				  && name == REGION_BLOCK_NAME_X_POS && !capture->x_seen) {
			capture->x_seen = true;
			capture->x_valid = type == TAG_INT;
			if(type == TAG_INT) {
				uint32_t value;
				if(!region_block_reader_u32(reader, &value))
					return false;
				capture->x = region_block_signed_u32(value);
				continue;
			}
		} else if(context == REGION_BLOCK_CONTEXT_LEVEL
				  && name == REGION_BLOCK_NAME_Z_POS && !capture->z_seen) {
			capture->z_seen = true;
			capture->z_valid = type == TAG_INT;
			if(type == TAG_INT) {
				uint32_t value;
				if(!region_block_reader_u32(reader, &value))
					return false;
				capture->z = region_block_signed_u32(value);
				continue;
			}
		} else if(context == REGION_BLOCK_CONTEXT_LEVEL
				  && name == REGION_BLOCK_NAME_BLOCKS
				  && !capture->blocks_seen) {
			capture->blocks_seen = true;
			capture->blocks_valid = type == TAG_BYTE_ARRAY;
			if(type == TAG_BYTE_ARRAY) {
				uint32_t length;
				if(!region_block_reader_u32(reader, &length))
					return false;
				capture->blocks_valid
					= length == CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT;
				if(capture->blocks_valid) {
					if(!region_block_reader_read(reader, capture->ids, length))
						return false;
				} else if(length > INT32_MAX
						  || !region_block_reader_skip(reader, length))
					return false;
				continue;
			}
		} else if(context == REGION_BLOCK_CONTEXT_LEVEL
				  && name == REGION_BLOCK_NAME_HEIGHTMAP && capture->heights
				  && !capture->heights_seen) {
			capture->heights_seen = true;
			capture->heights_valid = type == TAG_BYTE_ARRAY;
			if(type == TAG_BYTE_ARRAY) {
				uint32_t length;
				if(!region_block_reader_u32(reader, &length))
					return false;
				capture->heights_valid = length == CHUNK_SIZE * CHUNK_SIZE;
				if(capture->heights_valid) {
					if(!region_block_reader_read(reader, capture->heights, length))
						return false;
				} else if(length > INT32_MAX
						  || !region_block_reader_skip(reader, length))
					return false;
				continue;
			}
		} else if(context == REGION_BLOCK_CONTEXT_LEVEL
				  && name == REGION_BLOCK_NAME_DATA && capture->metadata
				  && !capture->data_seen) {
			capture->data_seen = true;
			capture->data_valid = type == TAG_BYTE_ARRAY;
			if(type == TAG_BYTE_ARRAY) {
				uint32_t length;
				if(!region_block_reader_u32(reader, &length))
					return false;
				capture->data_valid
					= length == CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2;
				if(capture->data_valid) {
					if(!region_block_reader_read(
						   reader, capture->metadata, length))
						return false;
				} else if(length > INT32_MAX
						  || !region_block_reader_skip(reader, length))
					return false;
				continue;
			}
		}

		if(!region_block_parse_payload(reader, type,
			   REGION_BLOCK_CONTEXT_OTHER, capture, depth + 1))
			return false;
	}
}

static bool region_block_parse_payload(struct region_block_reader* reader,
									   uint8_t type,
									   enum region_block_context context,
									   struct region_block_capture* capture,
									   unsigned depth) {
	(void)context;
	if((type == TAG_LIST || type == TAG_COMPOUND)
	   && depth > REGION_BLOCK_READER_MAX_DEPTH)
		return false;
	switch(type) {
	case TAG_BYTE:
		return region_block_reader_skip(reader, 1);
	case TAG_SHORT:
		return region_block_reader_skip(reader, 2);
	case TAG_INT:
	case TAG_FLOAT:
		return region_block_reader_skip(reader, 4);
	case TAG_LONG:
	case TAG_DOUBLE:
		return region_block_reader_skip(reader, 8);
	case TAG_BYTE_ARRAY:
	case TAG_INT_ARRAY:
	case TAG_LONG_ARRAY: {
		uint32_t count;
		if(!region_block_reader_u32(reader, &count) || count > INT32_MAX)
			return false;
		size_t width = type == TAG_BYTE_ARRAY ? 1
			: type == TAG_INT_ARRAY				 ? 4
												 : 8;
		if(count > SIZE_MAX / width)
			return false;
		return region_block_reader_skip(reader, (size_t)count * width);
	}
	case TAG_STRING: {
		uint16_t length;
		return region_block_reader_u16(reader, &length) && length <= INT16_MAX
			&& region_block_reader_skip(reader, length);
	}
	case TAG_LIST: {
		uint8_t child_type;
		uint32_t count;
		if(!region_block_reader_u8(reader, &child_type)
		   || !region_block_reader_u32(reader, &count) || count > INT32_MAX
		   || (count > 0
			   && (child_type == TAG_INVALID || child_type > TAG_LONG_ARRAY))
		   || count > REGION_BLOCK_READER_MAX_NODES - reader->nodes)
			return false;
		for(uint32_t k = 0; k < count; k++) {
			reader->nodes++;
			if(!region_block_parse_payload(reader, child_type,
				   REGION_BLOCK_CONTEXT_OTHER, capture, depth + 1))
				return false;
		}
		return true;
	}
	case TAG_COMPOUND:
		return region_block_parse_compound(reader, REGION_BLOCK_CONTEXT_OTHER,
			capture, depth);
	default:
		return false;
	}
}

static bool region_archive_stream_block_ids_file(struct region_archive* ra,
												 w_coord_t x, w_coord_t z,
												 uint32_t offset,
												 uint32_t sectors,
												 uint8_t* ids,
												 uint8_t* metadata);
static bool region_archive_stream_block_ids(struct region_archive* ra,
										w_coord_t x, w_coord_t z,
										uint8_t* ids, uint8_t* metadata) {
	int rx = x & (REGION_SIZE - 1);
	int rz = z & (REGION_SIZE - 1);
	uint32_t offset = ra->offsets[rx + rz * REGION_SIZE] >> 8;
	uint32_t sectors = ra->offsets[rx + rz * REGION_SIZE] & 0xFF;
	if(!ra->file || offset > (uint32_t)(LONG_MAX / REGION_SECTOR_SIZE))
		return false;
	/* G9 R19: this bounded streaming reader reads the FILE* directly; a record
	 * still queued is made durable-in-file first (barrier, rare path: portal
	 * search / respawn validation), and the worker is excluded while it
	 * streams. */
	if(s_rio_enabled
	   && rio_find_queued_write(ra, ra->offsets[rx + rz * REGION_SIZE])) {
		rio_wait_handle(ra);
		rio_reconcile(ra);
	}
	bool locked = rio_read_lock(ra);
	bool ok = region_archive_stream_block_ids_file(ra, x, z, offset, sectors,
												   ids, metadata);
	rio_read_unlock(locked);
	return ok;
}

static bool region_archive_stream_block_ids_file(struct region_archive* ra,
												 w_coord_t x, w_coord_t z,
												 uint32_t offset,
												 uint32_t sectors,
												 uint8_t* ids,
												 uint8_t* metadata) {
	clearerr(ra->file);
	if(fseek(ra->file, (long)offset * REGION_SECTOR_SIZE, SEEK_SET) != 0)
		return false;

	/* T1 (2026-08-24 stall investigation): the 4-byte length field and the
	 * 1-byte compression-type marker are ADJACENT on disk -- coalesce what
	 * were two small freads into one 5-byte read. This function's payload
	 * still streams through region_block_reader_refill's own bounded 1KB
	 * window (deliberately memory-bounded -- this is the portal-search/
	 * respawn-validation reader, see the struct's banner comment above);
	 * only the tiny fixed header read is coalesced here, matching the
	 * "two reads max" floor of the region-record read-coalescing work.
	 * Equivalent to the old chained reads: with only 5 bytes requested, the
	 * partial-tail edge case region_read_record handles doesn't arise here
	 * (either all 5 header bytes are physically present or this read fails
	 * outright, which is exactly what the old two-step version did too --
	 * the length-bound check below still runs before the type byte would
	 * have been trusted, so a bad length is rejected the same way either
	 * order). */
	uint8_t header[5];
	size_t allocation_bytes = (size_t)sectors * REGION_SECTOR_SIZE;
	if(region_io_fread(header, 1, sizeof(header), ra->file) != sizeof(header))
		return false;
	uint32_t length = conv_u32_native(header);
	uint8_t type = header[4];
	if(length < 2 || allocation_bytes < sizeof(uint32_t)
	   || (size_t)length > allocation_bytes - sizeof(uint32_t)
	   || (type != 1 && type != 2))
		return false;

	struct region_block_reader reader = {
		.file = ra->file,
		.compressed_remaining = length - 1,
		.nodes = 1,
	};
	reader.inflate.zalloc = region_block_zalloc;
	reader.inflate.zfree = region_block_zfree;
	reader.inflate.opaque = Z_NULL;
	int window_bits = type == 1 ? MAX_WBITS + 16 : MAX_WBITS;
	if(inflateInit2(&reader.inflate, window_bits) != Z_OK)
		return false;
	reader.initialized = true;

	struct region_block_capture capture = {
		.ids = ids,
		.metadata = metadata,
	};
	uint8_t root_type;
	bool valid = region_block_reader_u8(&reader, &root_type)
		&& root_type == TAG_COMPOUND
		&& region_block_reader_empty_root_name(&reader)
		&& region_block_parse_compound(
			&reader, REGION_BLOCK_CONTEXT_ROOT, &capture, 1);

	/* A valid record contains exactly one NBT root and exactly one zlib stream. */
	if(valid) {
		uint8_t trailing;
		if(region_block_reader_u8(&reader, &trailing) || reader.failed
		   || !reader.stream_end || reader.compressed_remaining != 0
		   || reader.inflate.avail_in != 0)
			valid = false;
	}

	if(reader.initialized)
		inflateEnd(&reader.inflate);
	return valid && capture.level_seen && capture.level_valid && capture.x_seen
		&& capture.x_valid && capture.x == x && capture.z_seen && capture.z_valid
		&& capture.z == z && capture.blocks_seen && capture.blocks_valid
		&& (!metadata || (capture.data_seen && capture.data_valid));
}

enum region_archive_read_result region_archive_get_block_ids(
	struct region_archive* ra, w_coord_t x, w_coord_t z, uint8_t* ids) {
	assert(ra && ids);
	region_archive_assert_owner(ra);
	bool exists = false;
	if(!region_archive_contains(ra, x, z, &exists))
		return REGION_ARCHIVE_READ_ERROR;
	if(!exists)
		return REGION_ARCHIVE_READ_ABSENT;
	return region_archive_stream_block_ids(ra, x, z, ids, NULL)
		? REGION_ARCHIVE_READ_OK
		: REGION_ARCHIVE_READ_ERROR;
}

enum region_archive_read_result region_archive_get_block_ids_metadata(
	struct region_archive* ra, w_coord_t x, w_coord_t z, uint8_t* ids,
	uint8_t* metadata) {
	assert(ra && ids && metadata);
	region_archive_assert_owner(ra);
	bool exists = false;
	if(!region_archive_contains(ra, x, z, &exists))
		return REGION_ARCHIVE_READ_ERROR;
	if(!exists)
		return REGION_ARCHIVE_READ_ABSENT;
	return region_archive_stream_block_ids(ra, x, z, ids, metadata)
		? REGION_ARCHIVE_READ_OK
		: REGION_ARCHIVE_READ_ERROR;
}

bool region_archive_get_blocks(struct region_archive* ra, w_coord_t x,
							   w_coord_t z, struct server_chunk* sc,
							   struct chunk_tile_entities* out_te) {
	return region_archive_get_chunk(ra, x, z, sc, out_te, NULL);
}

/* The decode half: a parsed chunk compound -> the resident arrays (one
 * MEM2 column slot) + tile/dynamic entities. `ra` may be NULL (r3b: a
 * record served from memory with the region closed): results are then
 * reported nowhere. Frees `chunk` in every path. */
static bool region_archive_chunk_from_nbt(struct region_archive* ra, nbt_node* chunk,
							  w_coord_t x, w_coord_t z, struct server_chunk* sc,
							  struct chunk_tile_entities* out_te,
							  struct chunk_entities* out_entities) {
	assert(chunk && sc);
	if(ra) region_result(ra, REGION_RESULT_BLOCKED, "chunk_schema");
	nbt_node* n_blocks = nbt_find_by_path(chunk, ".Level.Blocks");
	nbt_node* n_metadata = nbt_find_by_path(chunk, ".Level.Data");
	nbt_node* n_skyl = nbt_find_by_path(chunk, ".Level.SkyLight");
	nbt_node* n_torchl = nbt_find_by_path(chunk, ".Level.BlockLight");
	nbt_node* n_height = nbt_find_by_path(chunk, ".Level.HeightMap");

	if(!n_blocks || !n_metadata || !n_skyl || !n_torchl || !n_height
	   || n_blocks->type != TAG_BYTE_ARRAY || n_metadata->type != TAG_BYTE_ARRAY
	   || n_skyl->type != TAG_BYTE_ARRAY || n_torchl->type != TAG_BYTE_ARRAY
	   || n_height->type != TAG_BYTE_ARRAY
	   || n_blocks->payload.tag_byte_array.length
		   != CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT
	   || n_metadata->payload.tag_byte_array.length
		   != CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2
	   || n_skyl->payload.tag_byte_array.length
		   != CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2
	   || n_torchl->payload.tag_byte_array.length
		   != CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2
	   || n_height->payload.tag_byte_array.length != CHUNK_SIZE * CHUNK_SIZE) {
		nbt_free(chunk);
		return false;
	}

	// COPY the five arrays out of the nbt tree into MEM2 -- do NOT borrow.
	//
	// The old code detached the cNBT payloads (TAG_INVALID + pointer steal) and
	// parked them in the resident chunk for its whole life. cNBT allocates with
	// plain malloc = the ~7MB MEM1 newlib heap on Wii, so every DISK-loaded
	// column pinned ~82KB of MEM1 -- silently re-creating the exact P0 OOM the
	// worldgen path was fixed for (worldgen_alloc_chunk routes these same five
	// arrays through mem2_alloc; see its MEM1-RELIEF comment). A respawn or any
	// backtracking re-streams up to 121 columns from disk = ~9.9MB of MEM1
	// demand: the real-Wii 2026-06-07 watchdog crash showed exactly this
	// ("heap used 6751KB free 612KB"). The parse tree below is still transient
	// MEM1 (~100KB, freed before return) -- bounded spike, not residency.
	// INVARIANT (same as worldgen_alloc_chunk): the five resident chunk arrays
	// live in MEM2 via mem2_alloc, whatever path created them.
	/* One MEM2_POOL_COLUMN slot for the five arrays (server_world.h). On
	 * failure the caller falls through to MEM2-backed generation, same as an
	 * unreadable chunk. */
	if(ra) region_result(ra, REGION_RESULT_BLOCKED, "chunk_schema");
	if(!server_chunk_arrays_alloc(sc)) {
		if(ra) region_result(ra, REGION_RESULT_TRANSIENT, "chunk_arrays_oom");
		nbt_free(chunk);
		return false;
	}

	memcpy(sc->ids, n_blocks->payload.tag_byte_array.data,
		   CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT);
	memcpy(sc->metadata, n_metadata->payload.tag_byte_array.data,
		   CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2);
	memcpy(sc->lighting_sky, n_skyl->payload.tag_byte_array.data,
		   CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2);
	memcpy(sc->lighting_torch, n_torchl->payload.tag_byte_array.data,
		   CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2);
	memcpy(sc->heightmap, n_height->payload.tag_byte_array.data,
		   CHUNK_SIZE * CHUNK_SIZE);

	// Restore the persisted Beta populate state. A chunk saved with
	// TerrainPopulated=0 received only neighbour spill and still owes its own
	// populate(); a missing tag (old/foreign saves) is assumed populated.
	nbt_node* n_pop = nbt_find_by_path(chunk, ".Level.TerrainPopulated");
	sc->populated = (n_pop && n_pop->type == TAG_BYTE)
		? (n_pop->payload.tag_byte != 0)
		: true;
	/* Transient scheduled-tick reconstruction belongs to residency, never NBT.
	 * A caller may reuse an un-zeroed server_chunk, so initialize it explicitly
	 * on every successful archive construction path. */
	sc->load_ticks_rearmed = false;
	sc->load_tick_rearm_cursor = 0;
	/* Old CaveWii and Beta chunks can contain an empty TileEntities list while
	 * the flat compatibility archives still own rows. Only CaveWii's explicit
	 * full-image marker permits load to replace those rows for this chunk. */
	nbt_node* n_te_complete
		= nbt_find_by_path(chunk, ".Level.CaveWiiTileEntitiesComplete");
	sc->persisted_tile_entities_complete
		= n_te_complete && n_te_complete->type == TAG_BYTE
		&& n_te_complete->payload.tag_byte == 1;
	nbt_node* n_tile_entities
		= nbt_find_by_path(chunk, ".Level.TileEntities");
	if(!region_archive_tile_entities_shape_valid(
		   sc->persisted_tile_entities_complete,
		   n_tile_entities && n_tile_entities->type == TAG_LIST,
		   n_tile_entities && n_tile_entities->payload.tag_list)) {
		server_chunk_arrays_free(sc);
		sc->ids = sc->metadata = sc->lighting_sky = sc->lighting_torch
			= sc->heightmap = NULL;
		nbt_free(chunk);
		return false;
	}

	// Tile entities (chests/signs) ride along in the chunk record. Parse into the
	// caller's plain struct (it copies out, so freeing the tree below is safe).
	if(ra) region_result(ra, REGION_RESULT_TRANSIENT, "entity_decode");
	if(out_te
	   && !tile_entities_parse(
		   n_tile_entities, x, z, out_te)) {
		server_chunk_arrays_free(sc);
		sc->ids = sc->metadata = sc->lighting_sky = sc->lighting_torch
			= sc->heightmap = NULL;
		nbt_free(chunk);
		return false;
	}
	if(out_te)
		out_te->legacy_flat_complete
			= sc->persisted_tile_entities_complete;
	nbt_node* n_entities = nbt_find_by_path(chunk, ".Level.Entities");
	/* Track the raw TAG_List structure before the tolerant codec filters
	 * unknown/malformed optional compounds. A parsed count of zero cannot prove
	 * the disk list is empty, and skipping its later clear could resurrect data
	 * when a future build learns that record type. */
	sc->persisted_entities_nonempty
		= chunk_entities_nbt_list_nonempty(n_entities);
	if(out_entities
	   && !chunk_entities_parse(n_entities, x, z, out_entities)) {
		server_chunk_arrays_free(sc);
		sc->ids = sc->metadata = sc->lighting_sky = sc->lighting_torch
			= sc->heightmap = NULL;
		if(out_te)
			tile_entities_parse_free(out_te);
		nbt_free(chunk);
		return false;
	}

	nbt_free(chunk);

	return true;
}

static bool region_archive_get_chunk_impl(struct region_archive* ra, w_coord_t x,
							  w_coord_t z, struct server_chunk* sc,
							  struct chunk_tile_entities* out_te,
							  struct chunk_entities* out_entities) {
	assert(ra && sc);
	nbt_node* chunk = region_archive_read_chunk_nbt(ra, x, z, false, NULL);
	if(!chunk)
		return false;
	return region_archive_chunk_from_nbt(ra, chunk, x, z, sc, out_te, out_entities);
}
bool region_archive_served_record_for(w_coord_t x, w_coord_t z) {
	return s_served_record.armed && s_served_record.x == x && s_served_record.z == z
		&& s_served_record.len >= 5
		&& (size_t)conv_u32_native((uint8_t*)s_served_record.record) + 4 == s_served_record.len;
}
bool region_archive_get_chunk_served(w_coord_t x, w_coord_t z,
	struct server_chunk* sc, struct chunk_tile_entities* out_te,
	struct chunk_entities* out_entities) {
	if(!region_archive_served_record_for(x, z))
		return false;
	enum region_archive_result parse_result;
	errno = NBT_OK;
	nbt_node* chunk = region_record_parse(s_served_record.record,
		conv_u32_native((uint8_t*)s_served_record.record), s_served_record.record[4],
		x, z, false, NULL, &parse_result);
	if(!chunk)
		return false;
	s_served_records++;
	return region_archive_chunk_from_nbt(NULL, chunk, x, z, sc, out_te, out_entities);
}
bool region_archive_get_chunk(struct region_archive* ra, w_coord_t x,
							  w_coord_t z, struct server_chunk* sc,
							  struct chunk_tile_entities* out_te,
							  struct chunk_entities* out_entities) {
	(void)region_io_wait(ra, false);
	tps_note(region_tps_observe, TPS_ENTER, TPS_REGION_GET);
	ptime_t start = region_work_start();
	bool ok = region_archive_get_chunk_impl(ra, x, z, sc, out_te, out_entities);
	if(ok) region_result(ra, REGION_RESULT_OK, "loaded");
	region_work_end(2, start);
	tps_note(region_tps_observe, TPS_LEAVE, TPS_REGION_GET);
	return ok;
}

// Note: these helpers used to fclose(f) on every error path back when the
// caller did fopen/fclose around each call. With the cached FILE* on
// region_archive, closing here would invalidate ra->file for every future
// read or write. The helpers now just return false; the caller is
// responsible for the handle's lifetime (it lives until
// region_archive_destroy).

static bool file_overwrite_index(FILE* f, size_t index, uint32_t data) {
	assert(f);

	if(fseek(f, index * sizeof(uint32_t), SEEK_SET))
		return false;

	if(fwrite_u32(data, f) != 1)
		return false;

	return true;
}

/* CKPT-ORDER: the type byte file_overwrite_chunk frames a payload with. 2
 * (zlib) for everything this build encodes; region_archive_restore_stored
 * sets a stored record's own byte around its one commit (server thread, plain
 * path only) so a gzip record goes back as a gzip record. */
static uint8_t s_overwrite_type = 2;
static bool file_overwrite_chunk(FILE* f, size_t offset, void* data,
								 size_t length, uint32_t alloc_sectors,
								 bool pad) {
	assert(f && data && length > 0 && alloc_sectors > 0);

	if(fseek(f, offset, SEEK_SET))
		return false;

	if(fwrite_u32(length + 1, f) != 1)
		return false;

	if(fwrite((uint8_t[]) {s_overwrite_type}, sizeof(uint8_t), 1, f) != 1)
		return false;

#ifdef CAVEWII_REGION_ARCHIVE_TEST
	void (*hook)(void) = __atomic_load_n(&s_test_payload_hook, __ATOMIC_ACQUIRE);
	if(hook)
		hook();
#endif

	if(fwrite(data, length, 1, f) != 1)
		return false;

	// Pad to the ALLOCATED size (alloc_sectors covers the 5-byte header + data
	// -- the caller's ceil((len+5)/4096)). The old ceil(len/4096) target
	// under-padded whenever len+5 crossed a sector boundary, leaving the file
	// short of its own allocation: the next append then started past EOF
	// (2026-06-12 persistence audit).
	size_t total = (size_t)alloc_sectors * REGION_SECTOR_SIZE;

	if(pad && total > length + 5) {
		static const uint8_t zeroes[REGION_SECTOR_SIZE] = {0};
		size_t remaining = total - length - 5;
		while(remaining > 0) {
			size_t amount
				= remaining < sizeof(zeroes) ? remaining : sizeof(zeroes);
			if(fwrite(zeroes, amount, 1, f) != 1)
				return false;
			remaining -= amount;
		}
	}

	return true;
}

#ifdef CAVEWII_REGION_ARCHIVE_TEST
static enum region_archive_test_fail_stage region_archive_fail_stage
	= REGION_ARCHIVE_TEST_FAIL_NONE;

/* Wait for an asynchronous publication of THIS handle to finish, without
 * consuming its failure latch and without issuing a barrier of its own. Tests
 * that inspect the region file BYTES after region_archive_batch_end need it:
 * since round 5 that call only REQUESTS the publication. */
void region_archive_test_publish_wait(struct region_archive* ra) {
	(void)region_io_wait(ra, false);
	if(s_rio_enabled) {
		rio_wait_handle(ra);
		rio_reconcile(ra);
	}
}
void region_archive_test_fail_next(enum region_archive_test_fail_stage stage) {
	region_archive_fail_stage = stage;
}

static bool region_archive_test_should_fail(
						 enum region_archive_test_fail_stage stage) {
	if(region_archive_fail_stage != stage)
		return false;
	region_archive_fail_stage = REGION_ARCHIVE_TEST_FAIL_NONE;
	return true;
}
#endif

static bool region_archive_flush(FILE* f) {
	assert(f);
	return fflush(f) == 0;
}

/* Publish every index delta buffered by the current save batch.
 *
 * COST SHAPE -- this is the whole point of the batch. Per BATCH, whatever the
 * batch contains and however many header sectors it spans:
 *   1 fsync(region file)                        payload barrier for the batch
 *   1 fopen + fwrite + fsync + fclose + rename  ONE journal, all sectors
 *   N fwrite + 1 fsync                          the sectors themselves
 *   1 remove                                    retire; no fsync, see above
 * i.e. exactly THREE fsyncs and ONE directory transaction per publication.
 *
 * Round 1 paid the journal + rename + remove + a second fsync PER TOUCHED
 * SECTOR, and that is what kept the real-Wii far walk at 5x the pre-regression
 * REGION_COMMIT despite batching: a 512-byte header sector covers only four
 * chunk-z rows of a region, so a walk that evicts a spread of rows touches
 * several sectors per batch and the per-sector cost dominated the per-batch
 * saving. The pre-batch code paid all of it, plus two extra fsyncs and a full
 * re-read/re-crc/memcmp verify, for EVERY chunk.
 *
 * ORDERING INVARIANT (unchanged): a payload is durable before any on-disk index
 * entry names it, and the journal -- now carrying the before-image of EVERY
 * sector the batch touches -- is durable before the FIRST of those sectors is
 * touched, so the next open sees, for each sector, either the complete
 * before-image or the complete after-image. Per chunk that means the disk index
 * always names a fully written payload, never a mix. What batching gives up is
 * nothing about consistency; it is that an UNpublished batch reverts its chunks
 * to their previous on-disk contents after a power cut. That is precisely the
 * pre-journal (dab600e9) window, and the callers bound it to
 * SAVE_BATCH_MAX_TICKS.
 *
 * FAILURE: the deltas are rolled back in memory and, if the journal had already
 * been renamed into place, every sector it covers is restored on disk from its
 * before-image by region_index_recover(rollback). */
/* Bring the in-memory canonical bitmap into step with the stamps a publication
 * just wrote (`committed`), or forget them (`!committed`).
 *
 * The stamps themselves are no longer written here: they are part of the
 * batch's journalled sector set, so the bytes reach the card inside
 * region_publish_sectors' barrier together with the offset entries. All that is
 * left is the cache. A publication that FAILED forgets the bits of every slot
 * it touched rather than reasoning about which of them survived: the on-disk
 * flag may have been rolled back to a before-image whose clears are already
 * applied, and a forgotten bit costs one read-back, which is the direction
 * doubt is always resolved in. */
static void region_canon_publish(struct region_archive* ra, bool committed) {
	for(size_t k = 0; k < ra->pending_count; k++) {
		bool canonical = committed && ra->pending_canon[k];
		region_canon_set(ra, ra->pending_index[k], canonical);
		if(canonical)
			journal_stat(RJ_CANON_WRITES, 1);
	}
}

static bool region_archive_publish_pending(struct region_archive* ra,
										   bool check_undo) {
	assert(ra);
	if(!ra->pending_count)
		return true;
#ifdef PLATFORM_WII
	/* Async/resident SAVE may follow I/O in a different world/dimension. */
	save_path_set_parent(string_get_cstr(ra->file_name));
#endif
	FILE* f = ra->file;
	if(!f) {
		region_pending_rollback(ra);
		return false;
	}
	journal_stat(0, 1);
	journal_stat(1, (uint32_t)ra->pending_count);

	bool ok = true;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(region_archive_test_should_fail(REGION_ARCHIVE_TEST_FAIL_INDEX_WRITE))
		ok = false;
#endif
	/* THE STAMP THIS PUBLICATION WILL WRITE (round-4 fix round 2). One
	 * epoch-seconds reading for the whole batch, fixed here so the two passes
	 * that build a timestamp sector's after-image -- once into the journal
	 * record, once onto the card -- emit the same bytes. Bit 31 is added per
	 * slot from pending_canon[k] inside region_sector_images. There is no
	 * pessimistic pre-clear any more and no trailing per-chunk stamp: both were
	 * unjournalled writes into a sector shared by 128 slots, and both are now
	 * carried by the batch's own record. See THE CANONICAL FLAG'S DURABILITY.
	 *
	 * A stamp this layer cannot produce fails the publication rather than
	 * committing a record under a flag that may still claim canonical: the
	 * stamp is no longer forensic metadata that Beta's write() may swallow
	 * (decompile RegionFile.java:233-235), it gates the next save's read-back,
	 * and it is now inseparable from the index write itself. Documented in
	 * docs/deviations.md. */
	ra->publish_stamp = region_timestamp_now();
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(region_archive_test_should_fail(REGION_ARCHIVE_TEST_FAIL_TIMESTAMP_WRITE))
		ok = false;
#endif
	/* CKPT-ORDER: every before-image the undo journal took for this batch is
	 * on the card before the index may name a new record. Failing here is a
	 * pure in-memory rollback, exactly like the injected failures above. */
	if(ok && check_undo && s_undo_before_publish && !s_undo_before_publish())
		ok = false;

	/* The payload barrier for the WHOLE batch. Nothing below writes an index
	 * entry until every payload this batch appended is on the card. */
	if(ok && !region_durable(f))
		ok = false;
	if(ok)
		REGION_TRACE(RT_SYNC_REGION, ra, 0, 0);

	uint32_t sectors[REGION_HEADER_SECTORS];
	struct region_publish_set set;
	region_publish_set_of(ra, &set);
	size_t n = ok ? region_pending_sectors(&set, sectors) : 0;
	/* Journal every touched sector, THEN flip them. Nothing on disk has
	 * changed until the rename inside region_publish_journal, so a failure
	 * before it is a pure in-memory rollback. */
	if(ok)
		ok = n >= 1 && n <= REGION_HEADER_SECTORS
			&& region_publish_journal(ra, &set, sectors, n);
	if(!ok) {
		region_canon_publish(ra, false);
		region_pending_rollback(ra);
		uint32_t file_sectors;
		unsigned long file_bytes;
		clearerr(f);
		if(region_file_sector_count(f, &file_sectors, &file_bytes))
			rebuild_occupied_list(ra, file_sectors, file_bytes, false);
		return false;
	}

	ok = region_publish_sectors(ra, &set, sectors, n);
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(ok && region_archive_test_should_fail(REGION_ARCHIVE_TEST_FAIL_INDEX_FLUSH))
		ok = false;
#endif
	if(!ok) {
		/* The journal is in place and is the authority: roll every sector it
		 * covers back to its before-image, exactly as the per-chunk path did
		 * for its single sector. Then drop the unpublished deltas. */
		region_canon_publish(ra, false);
		region_pending_rollback(ra);
		if(!region_index_recover(ra, true)) {
			/* Recovery evidence must survive a failed repair; block this
			 * handle rather than let a later barrier claim success. */
			rio_read_file_close(ra);
			region_churn_fclose(f);
			ra->file = NULL;
			f = NULL;
		}
	} else {
		/* Committed. The per-chunk timestamps -- Beta's third write (payload,
		 * offset entry, then timestamp [decompile 740c583 RegionFile.java:232])
		 * -- went to the card inside region_publish_sectors' barrier, in the
		 * same crc'd record as the offset entries, so the order Beta writes in
		 * is preserved while the flag can no longer be durable ahead of the
		 * record it describes (round-4 fix round 2). Nothing is left to do here
		 * but retire the record and bring the in-memory bitmap into step.
		 *
		 * The retire is still safe with the SET already on the card: if its
		 * four bytes never reach it, the next open replays a record whose
		 * after-images ARE the live sectors, which is a no-op. If instead the
		 * sector barrier had not covered everything, replay finds the record
		 * not fully committed and restores every timestamp sector in it, so a
		 * flag can never survive over a record it does not describe. */
		if(!region_index_retire(ra))
			ok = false;
		region_canon_publish(ra, true);
		ra->pending_count = 0;
	}

	/* Whatever the outcome, the reserved old ranges of the deltas that left the
	 * pending list are no longer spoken for: rebuild so the allocator can reuse
	 * them on the next write. */
	{
		uint32_t file_sectors;
		unsigned long file_bytes;
		if(f) {
			clearerr(f);
			if(region_file_sector_count(f, &file_sectors, &file_bytes))
				rebuild_occupied_list(ra, file_sectors, file_bytes, false);
		}
	}
	return ok;
}

/* Site-tagged, optionally REGION_COMMIT-charged wrapper. Every publication in
 * the process passes through here, so region_archive_journal_stats can say
 * which caller paid for it -- the round-1 blind spot: publications reached from
 * region_archive_sync (the LRU region eviction and the checkpoint barrier) were
 * charged to REGION_SYNC only, so the PC harness read region_commit near zero
 * while the real Wii still spent 54 s in the journal. */
/* M3: run one publication and move the epoch. `sticky` asks for the refusal
 * latch on failure, and is set ONLY where the failure is reported LATER than
 * the call that caused it -- the batch seam and the helper thread. Every other
 * site (a batch of one, the overflow publish, the sync and destroy barriers)
 * returns its failure straight to the caller that asked for the write, so it
 * is surfaced by definition and must not block the next attempt. */
static bool region_publish_epoch_run(struct region_archive* ra, bool charge,
									 bool sticky, int job_slot,
									 bool check_undo) {
	uint32_t epoch = __atomic_load_n(&ra->save_epoch, __ATOMIC_ACQUIRE);
	bool ok;
	if(!charge) {
		ok = region_archive_publish_pending(ra, check_undo);
	} else {
		tps_note(region_tps_observe, TPS_ENTER, TPS_REGION_COMMIT);
		ptime_t start = region_work_start();
		ok = region_archive_publish_pending(ra, check_undo);
		region_work_end(4, start);
		tps_note(region_tps_observe, TPS_LEAVE, TPS_REGION_COMMIT);
	}
	/* S1: THE EPOCH IS CONSUMED EITHER WAY. It used to stay on E after a
	 * failure, which handed E to the next batch as well; that batch's success
	 * then wrote durable_epoch = E and the failed job's chunks read back
	 * DURABLE. An ordering counter that two different jobs can share cannot
	 * order anything, so failure advances it too, and durability is answered
	 * by this job's own record instead. */
	__atomic_store_n(&ra->save_epoch, epoch + 1, __ATOMIC_RELEASE);
	if(!ok && sticky) {
		/* region_pending_rollback has put ra->offsets back, so this job's
		 * chunks are still un-named on disk and server_world must write them
		 * again. The latch keeps the NEXT publication from running before the
		 * barrier has reported this one. */
		ra->publish_blocked = true;
	}
	/* Publish the record LAST: a reader that sees this job complete must
	 * already be able to see every store the publication made. */
	region_job_complete(ra, job_slot, ok);
	return ok;
}

/* The helper thread-s publication. Same bookkeeping as the batch seam (whose
 * journal_stat(RP_BATCH_END) was already paid when the request was made), and
 * the same sticky refusal, because its failure is only reported at the NEXT
 * barrier. */
static bool region_publish_pending_async(struct region_archive* ra) {
	/* S1: the slot was reserved by region_io_request before this handle was
	 * queued. Take it here so that EVERY exit below completes exactly one
	 * record -- an admitted job that returns without a completion would leave
	 * its chunks reading PENDING forever. */
	int job_slot = ra->job_slot;
	ra->job_slot = -1;
	if(!ra->pending_count) {
		region_job_complete(ra, job_slot, true);
		return true;
	}
	if(ra->publish_blocked) {
		region_job_complete(ra, job_slot, false);
		return false;
	}
	return region_publish_epoch_run(ra, false, true, job_slot, false);
}

static bool region_publish_pending_at(struct region_archive* ra, int site,
									  bool charge) {
	assert(ra);
	if(!ra->pending_count)
		return true;
	/* M3: refuse batch N+1 while batch N-s failure has not been surfaced. See
	 * region_publish_block_consume -- publishing here would advance the epoch
	 * past the failure and make the failed batch look durable. */
	if(ra->publish_blocked)
		return false;
	journal_stat(site, 1);
	journal_stat(RJ_INLINE_PUBS, 1);
	/* Inline publication: reserve and complete on the server thread, so the
	 * caller's save_state query right after the write already sees the
	 * outcome. */
	ptime_t inline_start = region_work_start();
	bool ok = region_publish_epoch_run(ra, charge, site == RP_BATCH_END,
									   region_job_reserve(ra), true);
	region_journal_note_us(RJ_INLINE_PUB_US, inline_start);
	return ok;
}

/* ===== G9 R19 deferred IO: the worker side ================================
 * Everything here runs on the region I/O helper (or, when it cannot exist, on
 * the server thread through the same function). It touches only the handle's
 * DISK-SIDE state -- ra->file, ra->journal, journal_seq/record/published,
 * rio_disk_dead, rio_poison_job -- and the op itself. */
#ifdef CAVEWII_REGION_ARCHIVE_TEST
static int s_rio_fail_kind;
void region_archive_test_rio_fail_next(int kind) {
	__atomic_store_n(&s_rio_fail_kind, kind, __ATOMIC_RELEASE);
}
static bool rio_test_fail(int kind) {
	int expected = kind;
	return __atomic_compare_exchange_n(&s_rio_fail_kind, &expected, 0, false,
									   __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
#endif

static bool rio_exec_write(struct region_archive* ra, struct region_io_op* op) {
	bool ok = ra->file && !ra->rio_disk_dead;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(ok && rio_test_fail(1))
		ok = false;
	if(ok && region_archive_test_should_fail(
				 REGION_ARCHIVE_TEST_FAIL_PAYLOAD_WRITE))
		ok = false;
#endif
	rio_disk_lock();
	if(ok)
		ok = file_overwrite_chunk(ra->file,
								  (size_t)(op->value >> 8) * REGION_SECTOR_SIZE,
								  op->data.data, op->data.len,
								  op->value & 0xFF, op->pad)
			&& region_archive_flush(ra->file);
	if(ok) {
		unsigned long end = (unsigned long)(op->value >> 8) * REGION_SECTOR_SIZE
			+ (op->pad ? (unsigned long)(op->value & 255) * REGION_SECTOR_SIZE
					   : (unsigned long)op->data.len + 5);
		if(end > ra->rio_disk_bytes)
			ra->rio_disk_bytes = end;
	}
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(ok && region_archive_test_should_fail(
				 REGION_ARCHIVE_TEST_FAIL_PAYLOAD_FLUSH))
		ok = false;
	if(ok && region_trace_armed())
		REGION_TRACE(RT_PAYLOAD, ra, op->value,
					 crc32((uint32_t)op->data.len, op->data.data,
						   (uInt)op->data.len));
#endif
	if(!ok) {
		if(ra->file)
			clearerr(ra->file);
		/* The index may never name this payload: its job must fail. */
		if(!__atomic_load_n(&ra->rio_ordered, __ATOMIC_ACQUIRE))
			ra->rio_poison_job = op->job;
	}
	rio_disk_unlock();
	return ok;
}

/* region_archive_publish_pending, step for step, over the op's immutable
 * delta set instead of the handle's live pending list -- the same sectors,
 * the same images, the same three fsyncs in the same order. Everything that
 * function did to SERVER state on its way out (rollback of ra->offsets, the
 * canonical bitmap, the occupied-list rebuild) is done by rio_settle_publish
 * on the server thread instead. */
static bool rio_exec_publish(struct region_archive* ra,
							 struct region_io_op* op) {
	if(op->committed) {
		rio_disk_lock();
		bool ok = region_index_retire(ra);
		rio_disk_unlock();
		return ok;
	}
	struct region_publish_set set = {
		.n = op->n,
		.index = op->index,
		.after = op->after,
		.canon = op->canon,
		.stamp = op->stamp,
	};
	if(!op->n)
		return true;
#ifdef PLATFORM_WII
	save_path_set_parent(string_get_cstr(ra->file_name));
#endif
	if(!ra->file || ra->rio_disk_dead || ra->rio_poison_job == op->job)
		return false;
	journal_stat(0, 1);
	journal_stat(1, (uint32_t)op->n);
	journal_stat(RJ_IO_ASYNC, 1);
	bool ok = true;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(rio_test_fail(2))
		ok = false;
	if(region_archive_test_should_fail(REGION_ARCHIVE_TEST_FAIL_INDEX_WRITE))
		ok = false;
	if(region_archive_test_should_fail(REGION_ARCHIVE_TEST_FAIL_TIMESTAMP_WRITE))
		ok = false;
#endif
	rio_disk_lock();
	if(ok && !region_durable(ra->file))
		ok = false;
	if(ok)
		__atomic_store_n(&ra->rio_read_bytes, ra->rio_disk_bytes, __ATOMIC_RELEASE);
	if(ok)
		REGION_TRACE(RT_SYNC_REGION, ra, 0, 0);
	uint32_t sectors[REGION_HEADER_SECTORS];
	size_t n = ok ? region_pending_sectors(&set, sectors) : 0;
	if(ok)
		ok = n >= 1 && n <= REGION_HEADER_SECTORS
			&& region_publish_journal(ra, &set, sectors, n);
	if(!ok) {
		clearerr(ra->file);
		rio_disk_unlock();
		return false; /* nothing on disk changed */
	}
	rio_disk_unlock();
	rio_disk_lock();
	ok = region_publish_sectors(ra, &set, sectors, n);
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(ok && region_archive_test_should_fail(REGION_ARCHIVE_TEST_FAIL_INDEX_FLUSH))
		ok = false;
#endif
	if(!ok) {
		/* The journal is the authority: restore every sector it covers. A
		 * failed repair leaves the header unknown -- block the handle (the
		 * synchronous path closes it; here the server's destroy will). */
		if(!region_index_recover(ra, true))
			ra->rio_disk_dead = true;
		rio_disk_unlock();
		return false;
	}
	op->committed = true;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(rio_test_fail(5)) {
		rio_disk_unlock();
		return false; /* retry retires only; never republishes committed headers */
	}
#endif
	if(!region_index_retire(ra))
		ok = false;
	rio_disk_unlock();
	return ok;
}

static bool rio_exec_sync(struct region_archive* ra) {
	bool ok = ra->file && !ra->rio_disk_dead;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(ok && (rio_test_fail(3)
		|| region_archive_test_should_fail(REGION_ARCHIVE_TEST_FAIL_SYNC)))
		ok = false;
#endif
	rio_disk_lock();
	if(ok)
		ok = region_durable(ra->file);
	if(ok)
		REGION_TRACE(RT_SYNC_REGION, ra, 1, 0);
	rio_disk_unlock();
	return ok;
}

/* SPECULATION GUARD. A publication that failed left the on-disk index naming
 * its deltas' old ranges, which the server already handed to later writes as
 * free (rebuild_occupied_list). Every op enqueued before the server saw that
 * failure carries the same (or an older) speculation generation: fail it
 * without touching the file. A dropped payload write poisons its job. */
static bool rio_speculation_broken(struct region_archive* ra,
								   struct region_io_op* op) {
	if(!ra->rio_failed_gen || op->spec_gen > ra->rio_failed_gen)
		return false;
	if(op->kind == RIO_OP_WRITE)
		ra->rio_poison_job = op->job;
	return true;
}

static bool rio_execute(struct region_io_op* op) {
	if(op->kind == RIO_OP_CALL)
		return op->call(op->ctx);
	if(rio_speculation_broken(op->ra, op))
		return false;
	bool ok;
	switch(op->kind) {
	case RIO_OP_WRITE: ok = rio_exec_write(op->ra, op); break;
	case RIO_OP_PUBLISH: ok = rio_exec_publish(op->ra, op); break;
	case RIO_OP_SYNC: ok = rio_exec_sync(op->ra); break;
	default: ok = false; break;
	}
	/* An uncommitted publication failure breaks the speculation for every
	 * op of this handle queued behind it. */
	if(!ok && !__atomic_load_n(&op->ra->rio_ordered, __ATOMIC_ACQUIRE)
	   && op->kind == RIO_OP_PUBLISH && !op->committed && op->n
	   && op->spec_gen > op->ra->rio_failed_gen)
		op->ra->rio_failed_gen = op->spec_gen;
	return ok;
}

/* ===== G9 R19 deferred IO: the server side ================================ */
static void rio_live_add(struct region_archive* ra) {
	for(size_t k = 0; k < s_rio_live_n; k++)
		if(s_rio_live[k] == ra)
			return;
	/* Bounded by the open handles (REGION_POOL_SLOTS plus the transient
	 * recovery handles); a full table would be a leak, not a load. */
	assert(s_rio_live_n < REGION_RIO_LIVE_MAX);
	if(s_rio_live_n < REGION_RIO_LIVE_MAX)
		s_rio_live[s_rio_live_n++] = ra;
}
static void rio_live_remove(struct region_archive* ra) {
	for(size_t k = 0; k < s_rio_live_n; k++)
		if(s_rio_live[k] == ra) {
			s_rio_live[k] = s_rio_live[--s_rio_live_n];
			return;
		}
}

static struct region_io_op* rio_op_alloc(uint8_t kind) {
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(!s_rio_admitting && rio_test_fail(4))
		return NULL;
#endif
	if(s_rio_admitting) {
		if(!s_rio_reserve_n) return NULL;
		struct region_io_op* op = s_rio_reserve[--s_rio_reserve_n];
		memset(op, 0, sizeof *op);
		op->kind = kind;
		op->job_slot = -1;
		return op;
	}
	rio_backpressure(0);
	if(s_rio_owned >= REGION_IO_OPS_MAX) return NULL;
	size_t bytes = kind == RIO_OP_PUBLISH ? sizeof(struct region_io_op)
										  : RIO_OP_SMALL;
	struct region_io_op* op = calloc(1, bytes);
	mem1_churn_acquire(MEM1_CHURN_IO, op, bytes);
	if(op) {
		s_rio_owned++;
		op->kind = kind;
		op->job_slot = -1;
		op->data = BUFFER_INIT;
	}
	return op;
}

/* Hand an op to the worker (or run it here when no worker can exist). It is
 * appended to the handle's submission list first; the server retires it. */
static void rio_enqueue(struct region_archive* ra, struct region_io_op* op) {
	op->ra = ra;
	op->spec_gen = ra->rio_spec_gen;
	op->next = op->ra_next = NULL;
	__atomic_store_n(&op->state, (uint32_t)RIO_OP_QUEUED, __ATOMIC_RELAXED);
	if(ra->rio_tail)
		ra->rio_tail->ra_next = op;
	else
		ra->rio_head = op;
	ra->rio_tail = op;
	ra->rio_ops++;
	rio_live_add(ra);
	rio_stat(0, 1);
	if(!region_io_start()) {
		/* No helper (creation failed): the same op, synchronously. */
		rio_finish(op, rio_execute(op));
		return;
	}
	thread_mutex_lock(&s_io_lock);
	if(s_io_stopping) {
		if(op->kind == RIO_OP_WRITE)
			ra->rio_poison_job = op->job;
		rio_finish(op, false);
		thread_mutex_unlock(&s_io_lock);
		return;
	}
	if(s_rio_q_tail)
		s_rio_q_tail->next = op;
	else
		s_rio_q_head = op;
	s_rio_q_tail = op;
	s_rio_incomplete++;
	__atomic_store_n(&ra->rio_incomplete, ra->rio_incomplete + 1,
					 __ATOMIC_RELEASE);
	rio_stat_peak(9, s_rio_incomplete);
	thread_mutex_unlock(&s_io_lock);
	thread_cond_broadcast(&s_io_wake);
}

static void rio_wait_note(ptime_t start) {
	rio_stat(5, 1);
	/* Also the round-5 "server waited for the helper" census (journal-stats
	 * slots 22/26, the heartbeat's io_wait_us), so a Wii run reads the same
	 * instrument whichever mode it ran. */
	journal_stat(RJ_IO_WAITS, 1);
#ifdef PLATFORM_WII
	uint32_t us = (uint32_t)(time_diff_s(start, time_get()) * 1e6f);
	rio_stat(6, us);
	if(s_region_profile)
		journal_stat(RJ_IO_WAIT_US, us);
#else
	(void)start;
#endif
}
static ptime_t rio_clock(void) {
#ifdef PLATFORM_WII
	return time_get();
#else
	return (ptime_t){0};
#endif
}
/* Barrier: every op of this handle has completed (not yet retired). */
static void rio_wait_handle_uw_impl(struct region_archive* ra) {
	if(!__atomic_load_n(&ra->rio_incomplete, __ATOMIC_ACQUIRE)) {
		rio_read_file_close(ra);
		return;
	}
	ptime_t start = rio_clock();
	uint32_t g9wt = g9_worst_tick_wait_begin();
	uint64_t so_wait = 0; SERVICE_OBSERVER(so_wait = service_observer_now());
	thread_mutex_lock(&s_io_lock);
	while(ra->rio_incomplete) {
		(void)rio_retry_locked(NULL); /* lifecycle barrier covers FIFO prefix */
		thread_cond_wait(&s_io_idle, &s_io_lock);
	}
	thread_mutex_unlock(&s_io_lock);
	g9_worst_tick_wait_end(G9WT_W_IO, g9wt);
	SERVICE_OBSERVER(service_observer_wait(G9WT_W_IO, so_wait, service_observer_now()));
	rio_wait_note(start);
	rio_read_file_close(ra);
}

static void rio_wait_handle(struct region_archive* ra) {
	unsigned uw_previous = hw_update_span_enter(HW_US_IO_WAIT);
	rio_wait_handle_uw_impl(ra);
	hw_update_span_leave(uw_previous);
}
/* Barrier: this op (and, FIFO, everything submitted before it) completed. */
static void rio_wait_op_uw_impl(struct region_io_op* op) {
	uint32_t st = __atomic_load_n(&op->state, __ATOMIC_ACQUIRE);
	if(st == RIO_OP_OK || (st == RIO_OP_FAILED && (!op->ra || !op->ra->rio_ordered)))
		return;
	ptime_t start = rio_clock();
	uint32_t g9wt = g9_worst_tick_wait_begin();
	uint64_t so_wait = 0; SERVICE_OBSERVER(so_wait = service_observer_now());
	thread_mutex_lock(&s_io_lock);
	while(__atomic_load_n(&op->state, __ATOMIC_ACQUIRE) == RIO_OP_QUEUED
		  || (op->ra && op->ra->rio_ordered
			  && __atomic_load_n(&op->state, __ATOMIC_ACQUIRE) == RIO_OP_FAILED)) {
		(void)rio_retry_locked(NULL);
		thread_cond_wait(&s_io_idle, &s_io_lock);
	}
	thread_mutex_unlock(&s_io_lock);
	g9_worst_tick_wait_end(G9WT_W_IO, g9wt);
	SERVICE_OBSERVER(service_observer_wait(G9WT_W_IO, so_wait, service_observer_now()));
	rio_wait_note(start);
}

static void rio_wait_op(struct region_io_op* op) {
	unsigned uw_previous = hw_update_span_enter(HW_US_IO_WAIT);
	rio_wait_op_uw_impl(op);
	hw_update_span_leave(uw_previous);
}

/* Read-side exclusion: only needed while one of THIS handle's ops is in
 * flight (the worker touches a FILE* only for an op it is running, and only
 * the server enqueues). */
static bool rio_read_lock(struct region_archive* ra) {
	if(!s_rio_enabled || !__atomic_load_n(&ra->rio_incomplete, __ATOMIC_ACQUIRE))
		return false;
	rio_stat(11, 1);
	uint32_t g9wt = g9_worst_tick_wait_begin();
	uint64_t so_wait = 0; SERVICE_OBSERVER(so_wait = service_observer_now());
	rio_disk_lock();
	g9_worst_tick_wait_end(G9WT_W_DISK, g9wt);
	SERVICE_OBSERVER(service_observer_wait(G9WT_W_DISK, so_wait, service_observer_now()));
	return true;
}
static void rio_read_unlock(bool locked) {
	if(locked)
		rio_disk_unlock();
}

/* Record ranges are copy-on-write and remain reserved while the server's
 * index names them. A queued newest range is read from rio_find_write;
 * otherwise no worker payload can overwrite this range. Use an independent
 * cursor so reads never acquire the worker's global SD-operation mutex.
 *
 * libfat snapshots file size at open and updates its directory entry at
 * fsync, not fflush. For a not-yet-synced extension, drain THIS handle and
 * use its original stream (without retiring/rolling back the selected index).
 * This is a real IO wait, still included in the existing IO/tick accounting.
 * No publication is added, advanced or acknowledged by a read. */
static void rio_read_file_close(struct region_archive* ra) {
	if(!ra || !ra->rio_read_file)
		return;
	(void)region_churn_fclose(ra->rio_read_file);
	ra->rio_read_file = NULL;
	ra->rio_read_file_bytes = 0;
}
static FILE* rio_record_file(struct region_archive* ra, uint32_t offset,
	size_t bytes) {
	if(!s_rio_enabled
	   || !__atomic_load_n(&ra->rio_incomplete, __ATOMIC_ACQUIRE)) {
		return ra->file;
	}
	unsigned long visible = __atomic_load_n(&ra->rio_read_bytes, __ATOMIC_ACQUIRE);
	uint64_t end = (uint64_t)offset * REGION_SECTOR_SIZE + bytes;
	if(end > visible) {
		rio_wait_handle(ra);
		return ra->file;
	}
	if(ra->rio_read_file && end <= ra->rio_read_file_bytes) {
		clearerr(ra->rio_read_file);
		return ra->rio_read_file;
	}
	rio_read_file_close(ra);
	FILE* f = region_churn_fopen_unbuffered(string_get_cstr(ra->file_name), "rb");
	if(!f)
		return NULL;
	ra->rio_read_file = f;
	ra->rio_read_file_bytes = visible;
	return f;
}
static bool rio_record_file_close(struct region_archive* ra, FILE* file) {
	if(!file)
		return false;
	if(file == ra->file)
		return true;
	if(file == ra->rio_read_file) {
		if(ferror(file)) {
			rio_read_file_close(ra);
			return false;
		}
		return true;
	}
	return region_churn_fclose(file) == 0;
}

/* The newest un-retired payload write of this handle that the in-memory
 * index entry `value` names, if any: read-after-write is served from it. */
/* Un-retired writes only (the block-ID streamer reads the FILE* itself). */
static const struct region_io_op* rio_find_queued_write(
	const struct region_archive* ra, uint32_t value) {
	const struct region_io_op* hit = NULL;
	for(const struct region_io_op* op = ra->rio_head; op; op = op->ra_next)
		if(op->kind == RIO_OP_WRITE && op->value == value)
			hit = op;
	return hit;
}
static const struct region_io_op* rio_find_write(
	const struct region_archive* ra, uint32_t value) {
	const struct region_io_op* hit = NULL;
	for(const struct region_io_op* op = ra->rio_head; op; op = op->ra_next)
		if(op->kind == RIO_OP_WRITE && op->value == value)
			hit = op;
	if(hit)
		return hit;
	/* g9-savemiss-1009: a RETIRED successful payload whose range is not yet
	 * visible to a fresh libfat handle (newest first). */
	for(const struct region_io_op* op = ra->rio_shadow; op; op = op->ra_next)
		if(op->value == value)
			return op;
	return NULL;
}
static const struct region_io_op* rio_find_publish(
	const struct region_archive* ra, uint16_t index, size_t* at) {
	const struct region_io_op* hit = NULL;
	for(const struct region_io_op* op = ra->rio_head; op; op = op->ra_next) {
		if(op->kind != RIO_OP_PUBLISH)
			continue;
		for(size_t k = 0; k < op->n; k++)
			if(op->index[k] == index) {
				hit = op;
				if(at)
					*at = k;
			}
	}
	return hit;
}
static struct region_io_op* rio_last_publish(struct region_archive* ra) {
	struct region_io_op* hit = NULL;
	for(struct region_io_op* op = ra->rio_head; op; op = op->ra_next)
		if(op->kind == RIO_OP_PUBLISH)
			hit = op;
	return hit;
}

/* A failed payload write of `job` stays un-retired (its bytes still serve
 * reads) until that job's publication has completed. */
static bool rio_job_resolved(const struct region_archive* ra,
							 const struct region_io_op* write) {
	for(const struct region_io_op* op = write->ra_next; op; op = op->ra_next)
		if(op->kind == RIO_OP_PUBLISH && op->job == write->job)
			return __atomic_load_n(&op->state, __ATOMIC_ACQUIRE)
				== RIO_OP_OK || (!ra->rio_ordered
				&& __atomic_load_n(&op->state, __ATOMIC_ACQUIRE) == RIO_OP_FAILED);
	return write->job != ra->cur_job;
}

/* A FAILED, uncommitted publication: the on-disk index still names each
 * delta's `old`. Put the in-memory view back -- but never over a NEWER
 * revision: if a later publication or the open batch rewrote the slot, the
 * newest value stays and only that holder's before-image (the range it keeps
 * reserved) is corrected to what the disk really names. */
static void rio_rollback_delta(struct region_archive* ra,
							   const struct region_io_op* failed, size_t k) {
	uint16_t index = failed->index[k];
	uint32_t newv = failed->after[k], oldv = failed->old[k];
	for(struct region_io_op* op = failed->ra_next; op; op = op->ra_next) {
		if(op->kind != RIO_OP_PUBLISH)
			continue;
		for(size_t j = 0; j < op->n; j++)
			if(op->index[j] == index) {
				if(op->old[j] == newv)
					op->old[j] = oldv;
				return;
			}
	}
	for(size_t j = 0; j < ra->pending_count; j++)
		if(ra->pending_index[j] == index) {
			if(ra->pending_old[j] == newv)
				ra->pending_old[j] = oldv;
			return;
		}
	if(ra->offsets[index] == newv)
		region_offset_store(ra, index, oldv);
}

/* Server-thread completion of one publication: exactly what the synchronous
 * region_archive_publish_pending did to server state after its disk work. */
static void rio_settle_publish(struct region_archive* ra,
							   const struct region_io_op* op, bool ok) {
	if(ok || op->committed) {
		for(size_t k = 0; k < op->n; k++) {
			region_canon_set(ra, op->index[k], op->canon[k]);
			if(op->canon[k])
				journal_stat(RJ_CANON_WRITES, 1);
		}
		if(!ok && op->sticky)
			ra->publish_blocked = true;
		return;
	}
	for(size_t k = 0; k < op->n; k++) {
		region_canon_set(ra, op->index[k], false);
		rio_rollback_delta(ra, op, k);
	}
	if(op->sticky)
		ra->publish_blocked = true;
	/* Everything enqueued from now on is allocated against the corrected
	 * (rolled-back) view, so it must not be aborted by this failure. */
	if(op->n && ra->rio_spec_gen <= op->spec_gen)
		ra->rio_spec_gen = op->spec_gen + 1;
}

static void rio_rebuild(struct region_archive* ra) {
	unsigned long bytes = ra->rio_file_bytes;
	uint32_t sectors = (uint32_t)((bytes + REGION_SECTOR_SIZE - 1)
								  / REGION_SECTOR_SIZE);
	rebuild_occupied_list(ra, sectors, bytes, false);
}

/* g9-savemiss-1009 (T1) RETIRED-PAYLOAD SHADOW. A completed payload write is
 * retired before the publication/fsync that makes its range visible to a
 * freshly opened libfat handle (rio_read_bytes). Reading that record back
 * used to drain the WHOLE handle (rio_record_file) -- on the r_memo3 real-Wii
 * run, one 402 ms barrier wait behind the startup save backlog inside the
 * first checkpoint's read-back. The op's own immutable bytes ARE what the
 * file holds at that copy-on-write range (the write succeeded; the range stays
 * reserved while the index names it; no later op of the handle writes it), so
 * keep them until the range becomes visible and serve the read-back exactly
 * like read-after-write. Lookup is by the exact index value, newest first,
 * after the un-retired ops. Any failed publication, a dead disk, destroy, or
 * the byte cap drops shadows -- the disk path (and its drain) remains. */
#define RIO_SHADOW_CAP (256u * 1024u)
static size_t s_rio_shadow_bytes; /* server thread */
static unsigned long rio_write_end(const struct region_io_op* op) {
	return (unsigned long)(op->value >> 8) * REGION_SECTOR_SIZE
		+ (op->pad ? (unsigned long)(op->value & 255) * REGION_SECTOR_SIZE
				   : (unsigned long)op->data.len + 5);
}
static void rio_shadow_prune(struct region_archive* ra, bool all) {
	const unsigned long visible
		= __atomic_load_n(&ra->rio_read_bytes, __ATOMIC_ACQUIRE);
	struct region_io_op** link = &ra->rio_shadow;
	while(*link) {
		struct region_io_op* op = *link;
		if(all || rio_write_end(op) <= visible) {
			*link = op->ra_next;
			assert(s_rio_shadow_bytes >= op->data.len);
			s_rio_shadow_bytes -= op->data.len;
			buffer_free(&op->data);
			rio_op_free(op);
		} else
			link = &op->ra_next;
	}
}
/* Take ownership of a retired OK write if its range is still invisible. */
static bool rio_shadow_keep(struct region_archive* ra, struct region_io_op* op) {
	if(ra->rio_disk_dead || ra->rio_dead_seen || !op->data.data
	   || rio_write_end(op)
		   <= __atomic_load_n(&ra->rio_read_bytes, __ATOMIC_ACQUIRE)
	   || op->data.len > RIO_SHADOW_CAP - s_rio_shadow_bytes)
		return false;
	s_rio_shadow_bytes += op->data.len;
	op->ra_next = ra->rio_shadow;
	ra->rio_shadow = op;
	return true;
}

/* Retire every completed op at the head of this handle's list, in order. */
static void rio_reconcile(struct region_archive* ra) {
	if(!s_rio_enabled)
		return;
	bool changed = false;
	while(ra->rio_head) {
		struct region_io_op* op = ra->rio_head;
		uint32_t st = __atomic_load_n(&op->state, __ATOMIC_ACQUIRE);
		if(st == RIO_OP_QUEUED)
			break;
		if(ra->rio_ordered && st == RIO_OP_FAILED) break;
		if(op->kind == RIO_OP_WRITE && (st == RIO_OP_FAILED || op->checkpoint_payload)
		   && !rio_job_resolved(ra, op))
			break;
		ra->rio_head = op->ra_next;
		if(!ra->rio_head)
			ra->rio_tail = NULL;
		ra->rio_ops--;
		ra->rio_errors_reconciled += __atomic_load_n(&op->errors, __ATOMIC_ACQUIRE);
		if(op->kind == RIO_OP_PUBLISH) {
			if(st != RIO_OP_OK)
				rio_shadow_prune(ra, true);
			rio_settle_publish(ra, op, st == RIO_OP_OK);
			rio_read_file_close(ra);
			changed = true;
		} else if(op->kind == RIO_OP_WRITE) {
			assert(s_rio_bytes >= op->data.len);
			s_rio_bytes -= op->data.len;
			if(st == RIO_OP_OK && rio_shadow_keep(ra, op))
				continue; /* the shadow list owns op and its bytes now */
			buffer_free(&op->data);
		} else {
			if(st != RIO_OP_OK) rio_shadow_prune(ra, true);
			if(op->fence) {
				op->fence->errors_done = ra->rio_errors_reconciled;
				op->fence->done = st == RIO_OP_OK;
				op->fence->op = NULL;
				continue; /* caller owns completion storage until consumed */
			}
		}
		rio_op_free(op);
	}
	rio_shadow_prune(ra, ra->rio_disk_dead || ra->rio_dead_seen);
	if(ra->rio_disk_dead)
		ra->rio_dead_seen = true;
	if(changed)
		rio_rebuild(ra);
	if(!ra->rio_head)
		rio_read_file_close(ra);
	if(!ra->rio_head && !ra->rio_shadow)
		rio_live_remove(ra);
}
static void rio_reconcile_all(void) {
	for(size_t k = s_rio_live_n; k-- > 0;)
		if(k < s_rio_live_n)
			rio_reconcile(s_rio_live[k]);
}

/* Bounded memory: wait (counted) for the worker rather than drop, coalesce
 * or reorder a write. */
static void rio_backpressure_uw_impl(size_t incoming) {
	for(;;) {
		uint32_t incomplete = __atomic_load_n(&s_rio_incomplete,
											  __ATOMIC_ACQUIRE);
		if(s_rio_bytes + s_rio_reserve_bytes + incoming <= REGION_IO_BYTES_MAX
		   && s_rio_owned < REGION_IO_OPS_MAX)
			return;
		rio_reconcile_all();
		incomplete = __atomic_load_n(&s_rio_incomplete, __ATOMIC_ACQUIRE);
		if(s_rio_bytes + s_rio_reserve_bytes + incoming <= REGION_IO_BYTES_MAX
		   && s_rio_owned < REGION_IO_OPS_MAX)
			return;
		if(!incomplete || !s_io_started)
			return; /* nothing left to wait for (failed writes awaiting their
					 * job): proceed; still bounded by REGION_BATCH_MAX */
		rio_stat(4, 1);
		ptime_t start = rio_clock();
		uint32_t g9wt = g9_worst_tick_wait_begin();
		uint64_t so_wait = 0; SERVICE_OBSERVER(so_wait = service_observer_now());
		thread_mutex_lock(&s_io_lock);
		while(s_rio_incomplete == incomplete) {
			(void)rio_retry_locked(NULL);
			thread_cond_wait(&s_io_idle, &s_io_lock);
		}
		thread_mutex_unlock(&s_io_lock);
		g9_worst_tick_wait_end(G9WT_W_IO, g9wt);
		SERVICE_OBSERVER(service_observer_wait(G9WT_W_IO, so_wait, service_observer_now()));
		rio_wait_note(start);
	}
}

static void rio_backpressure(size_t incoming) {
	unsigned uw_previous = hw_update_span_enter(HW_US_IO_WAIT);
	rio_backpressure_uw_impl(incoming);
	hw_update_span_leave(uw_previous);
}

/* Close the handle's pending deltas into ONE immutable publication. The
 * timestamp and the job id are frozen here, on the server thread, at the
 * logical point the synchronous path publishes. `wait` makes it a barrier
 * (an unbatched write, sync, destroy); `sticky` asks for the refusal latch on
 * a failure that is reported only at the NEXT barrier (batch end, overflow).
 * `*out_ok` receives the outcome when `wait` (always true otherwise). */
static bool rio_publish(struct region_archive* ra, int site, bool sticky,
						bool wait) {
	if(!ra->pending_count)
		return true;
	if(ra->publish_blocked)
		return false;
	journal_stat(site, 1);
	/* Legacy deferred batches retain their next-window barrier. An R24
	 * checkpoint stream owns distinct publications, ordered by the FIFO;
	 * only reserved-capacity/ring exhaustion may wait. */
	struct region_io_op* prev = rio_last_publish(ra);
	if(prev && !ra->rio_ordered)
		rio_wait_op(prev);
	rio_reconcile(ra);
	if(ra->publish_blocked)
		return false; /* the previous one failed: surfaced at the barrier */
	if(!ra->pending_count)
		return true;
	/* CKPT-ORDER: every before-image the undo journal took for this batch is
	 * durable on the card before the worker may publish the new index entry.
	 * Mirror region_archive_publish_pending's failure rollback so a later
	 * ckpt_undo_restore() cannot publish un-journaled deltas left in pending. */
	if(s_undo_before_publish && !s_undo_before_publish()) {
		region_canon_publish(ra, false);
		region_pending_rollback(ra);
		int job_slot = region_job_reserve(ra);
		__atomic_store_n(&ra->save_epoch,
						 __atomic_load_n(&ra->save_epoch, __ATOMIC_ACQUIRE) + 1,
						 __ATOMIC_RELEASE);
		region_job_complete(ra, job_slot, false);
		if(sticky)
			ra->publish_blocked = true;
		rio_shadow_prune(ra, true);
		rio_rebuild(ra);
		return false;
	}
	struct region_io_op local;
	struct region_io_op* op = rio_op_alloc(RIO_OP_PUBLISH);
	bool inline_run = op == NULL;
	if(inline_run) {
		memset(&local, 0, sizeof(local));
		local.kind = RIO_OP_PUBLISH;
		local.data = BUFFER_INIT;
		op = &local;
	}
	op->n = (uint8_t)ra->pending_count;
	for(size_t k = 0; k < ra->pending_count; k++) {
		op->index[k] = ra->pending_index[k];
		op->after[k] = ra->offsets[ra->pending_index[k]];
		op->old[k] = ra->pending_old[k];
		op->canon[k] = ra->pending_canon[k];
	}
	op->stamp = region_timestamp_now();
	op->sticky = sticky;
	op->job_slot = (int8_t)region_job_reserve(ra);
	op->job = ra->job_ring[op->job_slot].id;
	__atomic_store_n(&ra->save_epoch,
					 __atomic_load_n(&ra->save_epoch, __ATOMIC_ACQUIRE) + 1,
					 __ATOMIC_RELEASE);
	ra->pending_count = 0;
	/* The synchronous publication rebuilds the occupied list on its way out
	 * (the published deltas' old ranges are no longer spoken for). Do the
	 * same NOW, speculatively -- see rebuild_occupied_list. */
	rio_rebuild(ra);
	rio_stat(2, 1);
	if(inline_run) {
		/* Out of memory for the op: drain the handle, then the same
		 * publication synchronously on this thread. */
		rio_wait_handle(ra);
		rio_read_file_close(ra);
		op->ra = ra;
		bool ok = rio_execute(op);
		rio_finish(op, ok);
		rio_reconcile(ra);
		rio_settle_publish(ra, op, ok);
		rio_read_file_close(ra);
		rio_rebuild(ra);
		return ok;
	}
	rio_enqueue(ra, op);
	if(!wait)
		return true;
	rio_wait_op(op);
	bool ok = __atomic_load_n(&op->state, __ATOMIC_ACQUIRE) == RIO_OP_OK;
	rio_reconcile(ra); /* retires it (FIFO: everything before it is done) */
	return ok;
}

/* region_archive_commit_buffer in deferred mode: the same allocation, the
 * same batch join, the same validation -- but the payload write becomes an
 * op and the file length is the logical one. */
/* s_rio_steal_next (declared above): consume-once, server thread. */
static bool rio_commit_buffer(struct region_archive* ra, w_coord_t x,
							  w_coord_t z, const struct buffer* res) {
	struct buffer* steal = s_rio_steal_next;
	s_rio_steal_next = NULL;
	bool canonical = ra->next_write_canonical;
	ra->next_write_canonical = false;
	journal_stat(RJ_PAYLOAD_BYTES, (uint32_t)res->len);
	rio_reconcile(ra);
	if(!ra->file || ra->rio_dead_seen
	   || res->len > SIZE_MAX - sizeof(uint32_t) - sizeof(uint8_t)
			   - (REGION_SECTOR_SIZE - 1))
		return false;
	if(s_rio_admitting) {
		if(res->len > s_rio_reserve_bytes) return false;
	} else {
		rio_backpressure(res->len);
		/* Completed writes of a still-open batch also own their bytes.
		 * No incomplete worker op means no wait can create capacity. */
		if(s_rio_bytes + res->len > REGION_IO_BYTES_MAX) return false;
	}
	uint32_t new_data_sectors = (uint32_t)(
		(res->len + sizeof(uint32_t) + sizeof(uint8_t) + REGION_SECTOR_SIZE - 1)
		/ REGION_SECTOR_SIZE);
	if(new_data_sectors == 0 || new_data_sectors > UINT8_MAX)
		return false;

	if(ra->pending_count >= REGION_BATCH_MAX
	   && !rio_publish(ra, RP_OVERFLOW, true, false))
		return false;

	/* Multi-region checkpoint backpressure (Fable s19 B2 + C1: MUST run AND
	 * rio_op_alloc() MUST complete BEFORE old_data and new_offset are picked
	 * below, because both rio_publish(best) and rio_op_alloc()->rio_backpressure
	 * ->rio_reconcile_all() can update or roll back ra->offsets and
	 * ra->occupied_sorted): across 4+ open region batches, optional read-cache
	 * shadow entries (ra->rio_shadow) or completed-but-unpublished writes can
	 * fill REGION_IO_OPS_MAX before any single handle reaches REGION_BATCH_MAX.
	 * First evict optional shadow cache entries (disk reads still wait safely
	 * via rio_record_file), then flush the fullest open batch if slots are
	 * still exhausted. */
	if(!s_rio_admitting && s_rio_owned >= REGION_IO_OPS_MAX) {
		rio_reconcile_all();
		if(s_rio_owned >= REGION_IO_OPS_MAX) {
			for(size_t k = s_rio_live_n; k-- > 0;) {
				if(k < s_rio_live_n) {
					struct region_archive* cand = s_rio_live[k];
					if(cand && cand->rio_shadow) {
						rio_shadow_prune(cand, true);
						if(!cand->rio_head && !cand->rio_shadow)
							rio_live_remove(cand);
					}
				}
			}
		}
		if(s_rio_owned >= REGION_IO_OPS_MAX) {
			struct region_archive* best = NULL;
			for(size_t k = 0; k < s_rio_live_n; k++) {
				struct region_archive* cand = s_rio_live[k];
				if(cand && cand->pending_count > 0 && !cand->publish_blocked
				   && !cand->rio_ordered
				   && (!best || cand->pending_count > best->pending_count))
					best = cand;
			}
			if(best) {
				bool pub_ok = rio_publish(best, RP_OVERFLOW, true, true);
				rio_reconcile(best);
				if(best == ra && !pub_ok)
					return false;
			}
		}
		if(!ra->file || ra->rio_dead_seen)
			return false;
	}

	/* Allocate the write op BEFORE sampling ra->offsets[index] and scanning
	 * ra->occupied_sorted: rio_op_alloc() calls rio_backpressure(0) ->
	 * rio_reconcile_all(), which can settle an in-flight async publish failure
	 * on `ra` and roll ra->offsets / ra->occupied_sorted back to disk state. */
	struct region_io_op* op = rio_op_alloc(RIO_OP_WRITE);
	if(!op)
		return false; /* retryable: nothing joined, nothing written */
	if(!ra->file || ra->rio_dead_seen) {
		rio_op_free(op);
		return false;
	}

	int rx = x & (REGION_SIZE - 1);
	int rz = z & (REGION_SIZE - 1);
	size_t index = (size_t)(rx + rz * REGION_SIZE);
	uint32_t old_data = ra->offsets[index];
	uint32_t new_offset = 0;
	bool pad = false;
	for(size_t k = 0; k < ra->occupied_index; k++) {
		uint32_t off1 = ra->occupied_sorted[k] >> 8;
		uint32_t sec1 = ra->occupied_sorted[k] & 0xFF;
		uint32_t end1 = off1 + sec1;
		if(k + 1 >= ra->occupied_index) {
			new_offset = end1;
			pad = true;
			break;
		}
		uint32_t off2 = ra->occupied_sorted[k + 1] >> 8;
		if(off2 >= end1 && off2 - end1 >= new_data_sectors
		   && region_sanitize_offset(ra, end1, new_data_sectors) == end1) {
			new_offset = end1;
			break;
		}
	}
	if(pad)
		new_offset = region_sanitize_offset(ra, new_offset, new_data_sectors);
	bool success = new_offset >= 2 && new_offset <= 0xFFFFFFU
		&& region_sector_range_seekable(new_offset, new_data_sectors)
		&& new_data_sectors <= 0x1000000U - new_offset;
	if(!success) {
		rio_op_free(op);
		return false;
	}
	uint32_t new_data = (new_offset << 8) | new_data_sectors;

	op->checkpoint_payload = s_rio_admitting;
	if(steal && steal->data == res->data) {
		op->data = *steal;
		*steal = BUFFER_INIT;
	} else {
		op->data.data = malloc(res->len);
		if(!op->data.data) {
			rio_op_free(op);
			return false;
		}
		memcpy(op->data.data, res->data, res->len);
		op->data.len = res->len;
		op->data.cap = res->len;
	}

	bool joined = false;
	for(size_t k = 0; k < ra->pending_count; k++)
		if(ra->pending_index[k] == (uint16_t)index) {
			joined = true;
			break;
		}
	bool room = joined || ra->pending_count < REGION_BATCH_MAX;
	uint64_t join_before = ra->last_join_job;
	if(!joined && room) {
		ra->pending_index[ra->pending_count] = (uint16_t)index;
		ra->pending_old[ra->pending_count] = old_data;
		ra->pending_canon[ra->pending_count] = canonical;
		ra->pending_count++;
		if(!ra->cur_job)
			ra->cur_job = s_job_next++;
		ra->last_join_job = ra->cur_job;
	} else if(joined && room) {
		ra->last_join_job = ra->cur_job;
	}
	region_offset_store(ra, index, new_data);
	unsigned long prev_bytes = ra->rio_file_bytes;
	unsigned long end = pad
		? (unsigned long)(new_offset + new_data_sectors) * REGION_SECTOR_SIZE
		: (unsigned long)new_offset * REGION_SECTOR_SIZE + res->len + 5;
	if(end > ra->rio_file_bytes)
		ra->rio_file_bytes = end;
	bool validate_ok = true;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(joined && region_archive_test_should_fail(
			REGION_ARCHIVE_TEST_FAIL_REBUILD_VALIDATION))
		validate_ok = false;
#endif
	bool rebuilt = false;
	if(room && validate_ok) {
		unsigned long bytes = ra->rio_file_bytes;
		op->value = new_data;
		rebuilt = rebuild_occupied_list_with_write(
			ra, (uint32_t)((bytes + REGION_SECTOR_SIZE - 1) / REGION_SECTOR_SIZE),
			bytes, false, op);
	}
	if(!rebuilt) {
		/* Same unwind as the synchronous path: undo THIS write's join only
		 * (a minted-but-empty job id stays unused, answering PENDING). */
		if(!joined && room)
			ra->pending_count--;
		ra->last_join_job = join_before;
		region_offset_store(ra, index, old_data);
		ra->rio_file_bytes = prev_bytes;
		rio_rebuild(ra);
		buffer_free(&op->data);
		rio_op_free(op);
		return false;
	}
	if(joined)
		for(size_t k = 0; k < ra->pending_count; k++)
			if(ra->pending_index[k] == (uint16_t)index)
				ra->pending_canon[k] = canonical;
	op->job = ra->cur_job;
	op->value = new_data;
	op->pad = pad;
	if(s_rio_admitting) s_rio_reserve_bytes -= op->data.len;
	s_rio_bytes += op->data.len;
	rio_stat_peak(8, (uint32_t)s_rio_bytes);
	rio_stat(1, 1);
	rio_enqueue(ra, op);
	if(!ra->batch_open && !rio_publish(ra, RP_IMMEDIATE, false, !s_rio_admitting))
		return false;
	return true;
}

static void rio_sync_barrier_prologue(struct region_archive* ra) {
	if(!s_rio_enabled)
		return;
	rio_wait_handle(ra);
	rio_reconcile(ra);
}

static void region_archive_io_barrier_all_uw_impl(void) {
	if(!s_rio_enabled)
		return;
	if(s_io_started) {
		ptime_t start = rio_clock();
		uint32_t g9wt = g9_worst_tick_wait_begin();
		uint64_t so_wait = 0; SERVICE_OBSERVER(so_wait = service_observer_now());
		bool waited = false;
		thread_mutex_lock(&s_io_lock);
		while(s_rio_incomplete) {
			(void)rio_retry_locked(NULL);
			waited = true;
			thread_cond_wait(&s_io_idle, &s_io_lock);
		}
		thread_mutex_unlock(&s_io_lock);
		if(waited) {
			g9_worst_tick_wait_end(G9WT_W_IO, g9wt);
			SERVICE_OBSERVER(service_observer_wait(G9WT_W_IO, so_wait, service_observer_now()));
			rio_wait_note(start);
		}
	}
	rio_reconcile_all();
}

void region_archive_io_barrier_all(void) {
	unsigned uw_previous = hw_update_span_enter(HW_US_IO_WAIT);
	region_archive_io_barrier_all_uw_impl();
	hw_update_span_leave(uw_previous);
}

static bool rio_canon_inflight(const struct region_archive* ra, size_t index,
							   bool* canonical) {
	size_t at = 0;
	const struct region_io_op* op = rio_find_publish(ra, (uint16_t)index, &at);
	if(!op)
		return false;
	/* A failed-but-unreconciled publication will forget the bit: doubt
	 * resolves towards reading back. */
	*canonical = __atomic_load_n(&op->state, __ATOMIC_ACQUIRE) != RIO_OP_FAILED
		&& op->canon[at];
	return true;
}

bool region_archive_checkpoint_capacity(struct region_archive* ra) {
	rio_reconcile(ra);
	if(ra->publish_blocked || ra->rio_dead_seen) return false;
	unsigned pending = 0;
	for(unsigned k = 0; k < ra->job_count; k++)
		pending += __atomic_load_n(&ra->job_ring[(ra->job_head + k) % REGION_JOB_RECORDS].state,
			__ATOMIC_ACQUIRE) == REGION_SAVE_PENDING;
	/* Reserve an overflow + the checkpoint publication before trial work. */
	return pending + 2 <= REGION_JOB_RECORDS;
}
bool region_archive_checkpoint_reserve(unsigned handles) {
	assert(!s_rio_admitting);
	if(!s_rio_enabled || !region_io_start() || s_io_stopping) return false;
	rio_reconcile_all();
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(rio_test_fail(4)) return false;
#endif
	unsigned n = handles * 2 + 2;
	if(n > RIO_RESERVE_MAX || s_rio_owned + n > REGION_IO_OPS_MAX
	   || s_rio_bytes + REGION_CHECKPOINT_BYTES > REGION_IO_BYTES_MAX)
		return false;
	for(unsigned k = 0; k < n; k++) {
		struct region_io_op* op = calloc(1, sizeof *op);
		mem1_churn_acquire(MEM1_CHURN_IO, op, sizeof *op);
		if(!op) {
			while(s_rio_reserve_n) rio_op_free(s_rio_reserve[--s_rio_reserve_n]);
			return false;
		}
		s_rio_owned++;
		s_rio_reserve[s_rio_reserve_n++] = op;
	}
	s_rio_reserve_bytes = REGION_CHECKPOINT_BYTES;
	s_rio_admitting = true;
	return true;
}
uint32_t region_archive_checkpoint_pending_bytes(void) { return (uint32_t)s_rio_bytes; }
void region_archive_checkpoint_unreserve(void) {
	while(s_rio_reserve_n) rio_op_free(s_rio_reserve[--s_rio_reserve_n]);
	s_rio_reserve_bytes = 0;
	s_rio_admitting = false;
}
bool region_archive_checkpoint_ordered(struct region_archive* ra) {
	if(ra->rio_ordered) return true;
	/* Legacy completion and this handoff serialize under the worker lock.
	 * Already-completed failed jobs need legacy rollback/reconciliation;
	 * they cannot be relabelled as retryable parked R24 operations. */
	thread_mutex_lock(&s_io_lock);
	bool ready = true;
	for(struct region_io_op* op = ra->rio_head; op; op = op->ra_next)
		if(__atomic_load_n(&op->state, __ATOMIC_ACQUIRE) == RIO_OP_FAILED
		   || op->spec_gen < ra->rio_spec_gen) ready = false;
	if(ready) __atomic_store_n(&ra->rio_ordered, true, __ATOMIC_RELEASE);
	thread_mutex_unlock(&s_io_lock);
	return ready;
}
struct region_io_fence* region_archive_checkpoint_fence(struct region_archive* ra) {
	assert(s_rio_admitting && ra->rio_ordered);
	/* Completion lives in the tail of its reserved full-size sync op. */
	struct region_io_op* holder = rio_op_alloc(RIO_OP_SYNC);
	if(!holder) return NULL;
	struct region_io_fence* f = &holder->completion;
	memset(f, 0, sizeof *f);
	f->ra = ra;
	f->op = holder;
	f->errors_seen = ra->rio_errors_reconciled;
	if(!rio_publish(ra, RP_SYNC, false, false)) {
		rio_op_free(holder);
		return NULL;
	}
	holder->fence = f;
	rio_stat(3, 1);
	rio_enqueue(ra, holder);
	return f;
}
enum region_checkpoint_state region_archive_checkpoint_poll(
	struct region_io_fence* f, bool retry) {
	uint32_t errors = f->done ? f->errors_done : f->ra->rio_errors_reconciled;
	bool parked = false;
	if(!f->done) {
		for(struct region_io_op* op = f->ra->rio_head; op; op = op->ra_next) {
			errors += __atomic_load_n(&op->errors, __ATOMIC_ACQUIRE);
			if(__atomic_load_n(&op->state, __ATOMIC_ACQUIRE) == RIO_OP_FAILED) {
				parked = true;
				if(retry) {
					thread_mutex_lock(&s_io_lock);
					(void)rio_retry_locked(f->ra);
					thread_mutex_unlock(&s_io_lock);
				}
			}
			if(op == f->op) break;
		}
	}
	/* A lifecycle barrier can have retried an op before this poll. Retain
	 * that error evidence too; completing later cannot hide a failure. */
	if(errors != f->errors_seen || parked) {
		f->errors_seen = errors;
		return REGION_CHECKPOINT_FAILED;
	}
	if(!f->done) rio_reconcile(f->ra);
	return f->done ? REGION_CHECKPOINT_DURABLE : REGION_CHECKPOINT_PENDING;
}
void region_archive_checkpoint_release(struct region_io_fence* f) {
	assert(f->done && !f->op);
	struct region_io_op* holder = (struct region_io_op*)((char*)f - offsetof(struct region_io_op, completion));
	rio_op_free(holder);
}

/* A non-region job (level.dat) in the same FIFO: ordered after every region
 * op submitted before it, before every one submitted after -- the program
 * order the synchronous path writes in. */
struct region_io_call {
	struct region_io_op op;
};
struct region_io_call* region_archive_io_call_submit(bool (*fn)(void* ctx),
													 void* ctx) {
	if(!s_rio_enabled || !fn || !region_io_start())
		return NULL;
	rio_backpressure(0);
	if(s_rio_owned >= REGION_IO_OPS_MAX) return NULL;
	struct region_io_call* c = calloc(1, sizeof(*c));
	mem1_churn_acquire(MEM1_CHURN_IO, c, sizeof *c);
	if(!c)
		return NULL;
	s_rio_owned++;
	c->op.kind = RIO_OP_CALL;
	c->op.call = fn;
	c->op.ctx = ctx;
	c->op.data = BUFFER_INIT;
	c->op.job_slot = -1;
	rio_stat(0, 1);
	thread_mutex_lock(&s_io_lock);
	if(s_io_stopping) {
		thread_mutex_unlock(&s_io_lock);
		rio_op_free(&c->op);
		return NULL;
	}
	if(s_rio_q_tail)
		s_rio_q_tail->next = &c->op;
	else
		s_rio_q_head = &c->op;
	s_rio_q_tail = &c->op;
	s_rio_incomplete++;
	rio_stat_peak(9, s_rio_incomplete);
	thread_mutex_unlock(&s_io_lock);
	thread_cond_broadcast(&s_io_wake);
	return c;
}
bool region_archive_io_call_poll(const struct region_io_call* c, bool* ok) {
	uint32_t st = __atomic_load_n(&c->op.state, __ATOMIC_ACQUIRE);
	if(st == RIO_OP_QUEUED)
		return false;
	if(ok)
		*ok = st == RIO_OP_OK;
	return true;
}
bool region_archive_io_call_wait(struct region_io_call* c) {
	rio_wait_op(&c->op);
	bool ok = __atomic_load_n(&c->op.state, __ATOMIC_ACQUIRE) == RIO_OP_OK;
	rio_op_free(&c->op);
	return ok;
}

/* Cold map queries share the existing IO FIFO and stack. Only this singleton,
 * its exact-sized compressed copy (at most 255 sectors), and bounded inflate
 * state consume strict MEM2. The durable path streams 1 KiB at a time through
 * an unbuffered descriptor; it has no hidden stdio buffer in MEM1. */
#define REGION_MAP_RECORD_MAX (255u * REGION_SECTOR_SIZE - 5u)
#define REGION_MAP_PATH_MAX 1024u
struct region_map_snapshot {
	struct region_io_op op;
	struct region_block_reader reader;
	struct region_block_capture capture;
	uint8_t ids[CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT];
	uint8_t heights[CHUNK_SIZE * CHUNK_SIZE];
	char path[REGION_MAP_PATH_MAX];
	char sidecar[REGION_MAP_PATH_MAX + 9];
	uint8_t* compressed;
	size_t compressed_n;
	/* MAPFILL S2 r3: the framed record kept for the owner (keep_record) */
	uint8_t* record;
	size_t record_n;
	bool keep_record;
	uint32_t zlib_bytes;
	uint32_t path_hash, value, cold_epoch;
	w_coord_t x, z;
	bool submitted, cold;
	enum region_archive_read_result result;
	region_map_snapshot_transform transform;
	void* ctx;
};
static struct region_map_snapshot* s_map_snapshot;
static bool region_map_pending(const struct region_map_snapshot* s);
void region_archive_serve_record(uint32_t path_hash, w_coord_t x, w_coord_t z,
	const uint8_t* record, size_t len) {
	s_served_record.record = record;
	s_served_record.len = len;
	s_served_record.path_hash = path_hash;
	s_served_record.x = x;
	s_served_record.z = z;
	s_served_record.armed = record && len >= 5;
}
void region_archive_serve_record_clear(void) {
	memset(&s_served_record, 0, sizeof(s_served_record));
}
uint32_t region_archive_served_records(void) { return s_served_records; }
void region_archive_map_snapshot_keep_record(struct region_map_snapshot* s, bool keep) {
	if(s && !s->submitted) s->keep_record = keep;
}
bool region_archive_map_snapshot_take_record(struct region_map_snapshot* s,
	uint8_t** record, size_t* len) {
	if(!s || !record || !len || region_map_pending(s) || !s->record) return false;
	*record = s->record;
	*len = s->record_n;
	s->record = NULL;
	s->record_n = 0;
	return true;
}

uint32_t region_archive_map_path_hash(const char* path) {
	return region_path_hash(path);
}
uint32_t region_archive_map_snapshot_epoch(void) {
	return __atomic_load_n(&s_map_worker_epoch, __ATOMIC_ACQUIRE);
}
void region_archive_map_snapshot_observe(
	void (*invalidate)(uint32_t, w_coord_t, w_coord_t)) {
	s_map_invalidate = invalidate;
}
bool region_archive_map_snapshot_warmup(void) {
	return !s_io_stopping && region_io_start();
}
struct region_map_snapshot* region_archive_map_snapshot_create(void) {
	if(s_map_snapshot) return NULL;
	struct region_map_snapshot* s = mem2_alloc_strict_tagged(sizeof(*s), MEM2_T_REGION);
	if(s) memset(s, 0, sizeof(*s));
	s_map_snapshot = s;
	return s;
}
static bool region_map_pending(const struct region_map_snapshot* s) {
	return s && s->submitted
		&& __atomic_load_n(&s->op.state, __ATOMIC_ACQUIRE) == RIO_OP_QUEUED;
}
static uint32_t region_map_pin_skip(const struct region_archive* ra,
	uint32_t offset, uint32_t sectors) {
	const struct region_map_snapshot* s = s_map_snapshot;
	if(region_map_pending(s) && !s->compressed && !s->cold
	   && s->path_hash == ra->path_hash && (s->value & 255u)) {
		uint32_t start = s->value >> 8, end = start + (s->value & 255u);
		if(offset < end && start < offset + sectors) return end;
	}
	return offset;
}
static void region_map_cancel_hash(uint32_t hash) {
	struct region_map_snapshot* s = s_map_snapshot;
	/* Opening/recovering ordinary terrain must never wait for a map query.
	 * Permit the race and reject its result, before any cache publication. */
	if(s && s->submitted && s->cold && (!hash || s->path_hash == hash))
		__atomic_fetch_add(&s_map_cold_epoch, 1u, __ATOMIC_RELEASE);
}
union region_map_alloc_header { long double align; size_t bytes; };
static voidpf region_map_zalloc(voidpf ctx, uInt items, uInt size) {
	struct region_map_snapshot* s = ctx;
	if(size && items > (SIZE_MAX - sizeof(union region_map_alloc_header)) / size)
		return NULL;
	size_t bytes = (size_t)items * size + sizeof(union region_map_alloc_header);
	if(bytes > 64u * 1024u - s->zlib_bytes) return NULL;
	union region_map_alloc_header* p = mem2_alloc_strict_tagged(bytes, MEM2_T_REGION);
	if(!p) return NULL;
	p->bytes = bytes;
	__atomic_fetch_add(&s->zlib_bytes, (uint32_t)bytes, __ATOMIC_RELAXED);
	return p + 1;
}
static void region_map_zfree(voidpf ctx, voidpf address) {
	struct region_map_snapshot* s = ctx;
	if(!address) return;
	union region_map_alloc_header* p = (union region_map_alloc_header*)address - 1;
	__atomic_fetch_sub(&s->zlib_bytes, (uint32_t)p->bytes, __ATOMIC_RELAXED);
	mem2_free_sized(p, p->bytes);
}
static bool region_map_parse(struct region_map_snapshot* s, uint8_t type) {
	struct region_block_reader* r = &s->reader;
	r->nodes = 1;
	r->inflate.zalloc = region_map_zalloc;
	r->inflate.zfree = region_map_zfree;
	r->inflate.opaque = s;
	if(inflateInit2(&r->inflate, type == 1 ? MAX_WBITS + 16 : MAX_WBITS) != Z_OK)
		return false;
	memset(&s->capture, 0, sizeof(s->capture));
	s->capture.ids = s->ids;
	s->capture.heights = s->heights;
	uint8_t root, trailing;
	bool ok = region_block_reader_u8(r, &root) && root == TAG_COMPOUND
		&& region_block_reader_empty_root_name(r)
		&& region_block_parse_compound(r, REGION_BLOCK_CONTEXT_ROOT,
			&s->capture, 1);
	if(ok && (region_block_reader_u8(r, &trailing) || r->failed
		|| !r->stream_end || r->compressed_remaining || r->inflate.avail_in))
		ok = false;
	inflateEnd(&r->inflate);
	const struct region_block_capture* c = &s->capture;
	/* RetroMCP b1.7.3 server ChunkLoader.java:155,159 restores saved Blocks
	 * and HeightMap; ItemMap.java:85 samples that exact height map. */
	return ok && c->level_seen && c->level_valid && c->x_seen && c->x_valid
		&& c->x == s->x && c->z_seen && c->z_valid && c->z == s->z
		&& c->blocks_seen && c->blocks_valid
		&& c->heights_seen && c->heights_valid;
}
/* A healthy retired v3 sidecar is inert. A newer record still needs ordinary
 * owner recovery; read-only map queries must not choose its partial header. */
static int region_map_open_read(const char* path) {
#ifdef _WIN32
	return open(path, O_RDONLY | O_BINARY);
#else
	return open(path, O_RDONLY);
#endif
}
static bool region_map_journal_safe(struct region_map_snapshot* s) {
	snprintf(s->sidecar, sizeof(s->sidecar), "%s.idx", s->path);
	int fd = region_map_open_read(s->sidecar);
	if(fd < 0) return errno == ENOENT;
	uint8_t head[REGION_JOURNAL_HEAD + REGION_JOURNAL_REC_HEAD];
	int n = read(fd, head, sizeof(head));
	bool ok = n >= REGION_JOURNAL_HEAD + 4
		&& !memcmp(head, REGION_JOURNAL_MAGIC, 8)
		&& (conv_u32_native(head + 8) ^ conv_u32_native(head + 12)) == UINT32_MAX;
	if(ok && !memcmp(head + REGION_JOURNAL_HEAD, "CWRC", 4))
		ok = n == (int)sizeof(head)
			&& conv_u32_native(head + REGION_JOURNAL_HEAD + 8)
				<= conv_u32_native(head + 8);
	if(close(fd)) ok = false;
	return ok;
}
static bool region_map_run_body(struct region_map_snapshot* s) {
	if(s->cold && !s->compressed && s->cold_epoch
	   != __atomic_load_n(&s_map_cold_epoch, __ATOMIC_ACQUIRE)) return true;
	memset(&s->reader, 0, sizeof(s->reader));
	bool ok = false;
	int fd = -1;
	if(s->compressed) {
		s->reader.memory = s->compressed;
		s->reader.compressed_remaining = s->compressed_n;
		ok = region_map_parse(s, 2);
		if(ok && s->keep_record) {
			/* frame the owner-supplied payload exactly as the file would */
			s->record_n = s->compressed_n + 5;
			s->record = mem2_alloc_strict_tagged(s->record_n, MEM2_T_REGION);
			if(s->record) {
				conv_native_u32((uint32_t)s->compressed_n + 1, s->record);
				s->record[4] = 2;
				memcpy(s->record + 5, s->compressed, s->compressed_n);
			} else
				s->record_n = 0;
		}
	} else if(!s->cold && !s->value) {
		s->result = REGION_ARCHIVE_READ_ABSENT;
		return true;
	} else {
		if(s->cold) {
			/* Recovery owns journal replay/rollback. A query must never expose
			 * an uncertain header or mutate the world to make it readable. */
			struct stat journal;
			if(!region_map_journal_safe(s)) return true;
			snprintf(s->sidecar, sizeof(s->sidecar), "%s.idx_new", s->path);
			if(!stat(s->sidecar, &journal) || errno != ENOENT) return true;
		}
		fd = region_map_open_read(s->path);
		if(fd < 0) {
			if(s->cold && errno == ENOENT) s->result = REGION_ARCHIVE_READ_ABSENT;
			return true;
		}
		uint32_t value = s->value;
		uint8_t header[5];
		struct stat file_stat;
		if(fstat(fd, &file_stat) || file_stat.st_size < 2 * REGION_SECTOR_SIZE)
			goto done;
		if(s->cold) {
			size_t index = (s->x & (REGION_SIZE - 1))
				+ (s->z & (REGION_SIZE - 1)) * REGION_SIZE;
			if(lseek(fd, (long)index * 4, SEEK_SET) < 0
			   || read(fd, header, 4) != 4) goto done;
			value = conv_u32_native(header);
			if(!value) {
				s->result = REGION_ARCHIVE_READ_ABSENT;
				goto done;
			}
		}
		uint32_t offset = value >> 8, sectors = value & 255u;
		if(offset < 2 || !sectors || offset > (uint32_t)(LONG_MAX / REGION_SECTOR_SIZE)
		   || (uint64_t)(offset + sectors) * REGION_SECTOR_SIZE
				> (uint64_t)file_stat.st_size) goto done;
		if(s->cold) {
			/* Open's salvage would reject conflicting ownership. A read-only
			 * query refuses overlaps rather than guessing which claim survives. */
			if(lseek(fd, 0, SEEK_SET) < 0) goto done;
			size_t selected = (s->x & (REGION_SIZE - 1))
				+ (s->z & (REGION_SIZE - 1)) * REGION_SIZE;
			for(size_t base = 0; base < REGION_SIZE * REGION_SIZE; base += 256) {
				if(read(fd, s->reader.compressed, 1024) != 1024) goto done;
				for(size_t k = 0; k < 256; k++) {
					uint32_t other = conv_u32_native(s->reader.compressed + k * 4);
					uint32_t start = other >> 8, count = other & 255u;
					if(base + k != selected && start >= 2 && count
					   && start < offset + sectors && offset < start + count)
						goto done;
				}
			}
		}
		if(lseek(fd, (long)offset * REGION_SECTOR_SIZE, SEEK_SET) < 0
		   || read(fd, header, sizeof(header)) != (int)sizeof(header)) goto done;
		uint32_t length = conv_u32_native(header);
		if(length < 2 || length > sectors * REGION_SECTOR_SIZE - 4u
		   || (header[4] != 1 && header[4] != 2)) goto done;
		if(s->keep_record) {
			/* MAPFILL S2 r3: read the whole framed record once (one read of
			 * the record's own size, off the tick) and parse it from memory;
			 * the owner installs the chunk from this copy later. */
			s->record_n = (size_t)length + 4;
			s->record = mem2_alloc_strict_tagged(s->record_n, MEM2_T_REGION);
			if(!s->record) {
				s->record_n = 0;
				goto done;
			}
			memcpy(s->record, header, 5);
			size_t want = length - 1, got = 0;
			while(got < want) {
				int n = read(fd, s->record + 5 + got, want - got);
				if(n <= 0) break;
				got += (size_t)n;
			}
			if(got != want) goto done;
			s->reader.memory = s->record + 5;
			s->reader.compressed_remaining = want;
			ok = region_map_parse(s, header[4]);
		} else {
			s->reader.map_io = true;
			s->reader.map_fd = fd;
			s->reader.compressed_remaining = length - 1;
			ok = region_map_parse(s, header[4]);
		}
	}
done:
	if(fd >= 0 && close(fd)) {
		ok = false;
		s->result = REGION_ARCHIVE_READ_ERROR;
	}
	if(s->cold && !s->compressed && s->cold_epoch
	   != __atomic_load_n(&s_map_cold_epoch, __ATOMIC_ACQUIRE)) ok = false;
	if(ok) {
		if(s->transform) s->transform(s->ids, s->heights, s->ctx);
		s->result = REGION_ARCHIVE_READ_OK;
	} else if(s->record) {
		mem2_free_sized(s->record, s->record_n);
		s->record = NULL;
		s->record_n = 0;
	}
	/* Map read errors are query results, not failed save publications. */
	return true;
}
static bool region_map_run(void* ctx) {
	/* Priority demotion to 48 is handled centrally for all RIO_OP_CALL jobs
	 * in region_io_entry(). */
	return region_map_run_body((struct region_map_snapshot*)ctx);
}
bool region_archive_map_snapshot_submit(struct region_map_snapshot* s,
	struct region_archive* ra, const char* path, w_coord_t x, w_coord_t z,
	const struct buffer* raw_zlib, region_map_snapshot_transform transform,
	void* ctx) {
	if(!s || s != s_map_snapshot || s->submitted || !s_io_started
	   || s_io_stopping || s_rio_owned >= REGION_IO_OPS_MAX) return false;
	if(ra) {
		region_archive_assert_owner(ra);
		if(CHUNK_REGION_COORD(x) != ra->x || CHUNK_REGION_COORD(z) != ra->z)
			return false;
		if(!raw_zlib) {
			struct thread_mutex_guard guard;
			if(!thread_mutex_try_guard(&s_io_lock, &guard)) return false;
			bool ready = ra->io_state == RIO_IDLE;
			thread_mutex_release_guard(&s_io_lock, &guard);
			if(!ready) return false;
		}
		path = string_get_cstr(ra->file_name);
	}
	if(!path || strlen(path) >= sizeof(s->path)) return false;
	s->path_hash = region_path_hash(path);
	if(!ra && !raw_zlib) {
		/* An owner must supply its live index: disk headers can lag a batch. */
		if(s_open_regions_overflow) return false;
		for(size_t k = 0; k < REGION_OPEN_TABLE_MAX; k++)
			if(s_open_regions[k].count && s_open_regions[k].hash == s->path_hash)
				return false;
	}
	s->value = ra ? ra->offsets[(x & (REGION_SIZE - 1))
		+ (z & (REGION_SIZE - 1)) * REGION_SIZE] : 0;
	const struct region_io_op* queued = ra && !raw_zlib
		? rio_find_write(ra, s->value) : NULL;
	const struct buffer* bytes = raw_zlib ? raw_zlib : queued ? &queued->data : NULL;
	if(ra && !bytes && ra->rio_dead_seen)
		return false;
	if(bytes) {
		if(!bytes->data || !bytes->len || bytes->len > REGION_MAP_RECORD_MAX)
			return false;
		s->compressed = mem2_alloc_strict_tagged(bytes->len, MEM2_T_REGION);
		if(!s->compressed) return false;
		s->compressed_n = bytes->len;
		memcpy(s->compressed, bytes->data, bytes->len);
	}
	strcpy(s->path, path);
	s->x = x; s->z = z; s->cold = !ra;
	s->cold_epoch = __atomic_load_n(&s_map_cold_epoch, __ATOMIC_ACQUIRE);
	s->transform = transform; s->ctx = ctx;
	s->result = REGION_ARCHIVE_READ_ERROR;
	memset(&s->op, 0, sizeof(s->op));
	s->op.kind = RIO_OP_CALL;
	s->op.call = region_map_run;
	s->op.ctx = s;
	s->op.job_slot = -1;
	struct thread_mutex_guard guard;
	if(!thread_mutex_try_guard(&s_io_lock, &guard)) goto refused;
	if(s_io_stopping) {
		thread_mutex_release_guard(&s_io_lock, &guard);
		goto refused;
	}
	s->submitted = true;
	assert(!s->record);
	s_rio_owned++;
	if(s_rio_q_tail) s_rio_q_tail->next = &s->op;
	else s_rio_q_head = &s->op;
	s_rio_q_tail = &s->op;
	s_rio_incomplete++;
	thread_mutex_release_guard(&s_io_lock, &guard);
	/* Broadcast strictly AFTER releasing the IRQ-masked guard so waking the
	 * priority-64 worker cannot enqueue a waiter on s_io_lock inside guard. */
	thread_cond_broadcast(&s_io_wake);
	return true;
refused:
	if(s->compressed) mem2_free_sized(s->compressed, s->compressed_n);
	s->compressed = NULL; s->compressed_n = 0;
	return false;
}
bool region_archive_map_snapshot_poll(const struct region_map_snapshot* s,
	enum region_archive_read_result* result) {
	if(!s || !s->submitted || region_map_pending(s)) return false;
	if(result) *result = s->cold && !s->compressed
		&& s->cold_epoch != __atomic_load_n(&s_map_cold_epoch, __ATOMIC_ACQUIRE)
		? REGION_ARCHIVE_READ_ERROR : s->result;
	return true;
}
bool region_archive_map_snapshot_release(struct region_map_snapshot* s) {
	if(!s || region_map_pending(s)) return false;
	if(s->submitted) { assert(s_rio_owned); s_rio_owned--; }
	if(s->compressed) mem2_free_sized(s->compressed, s->compressed_n);
	s->compressed = NULL; s->compressed_n = 0; s->submitted = false;
	if(s->record) mem2_free_sized(s->record, s->record_n);
	s->record = NULL; s->record_n = 0; s->keep_record = false;
	return true;
}
size_t region_archive_map_snapshot_bytes(const struct region_map_snapshot* s) {
	return s ? sizeof(*s) + s->compressed_n + s->record_n
		+ __atomic_load_n(&s->zlib_bytes, __ATOMIC_RELAXED) : 0;
}
size_t region_archive_map_snapshot_limit_bytes(void) {
	return sizeof(struct region_map_snapshot) + REGION_MAP_RECORD_MAX + 64u * 1024u;
}
void region_archive_map_snapshot_destroy(struct region_map_snapshot* s) {
	if(!s) return;
	assert(s == s_map_snapshot);
	if(region_map_pending(s)) rio_wait_op(&s->op);
	(void)region_archive_map_snapshot_release(s);
	s_map_snapshot = NULL;
	mem2_free_sized(s, sizeof(*s));
}

bool region_archive_logical_file_size(const char* path, unsigned long* bytes) {
	if(!s_rio_enabled || !path)
		return false;
	for(size_t k = 0; k < s_rio_live_n; k++)
		if(!strcmp(string_get_cstr(s_rio_live[k]->file_name), path)) {
			*bytes = s_rio_live[k]->rio_file_bytes;
			return true;
		}
	return false;
}

bool region_archive_snapshot_logical_sizes(
	struct region_logical_size_entry** out_entries, size_t* out_count) {
	assert(out_entries && out_count);
	*out_entries = NULL;
	*out_count = 0;
	if(!s_rio_enabled || s_rio_live_n == 0)
		return true;
	size_t n = s_rio_live_n;
	struct region_logical_size_entry* arr = calloc(n, sizeof(*arr));
	if(!arr)
		return false;
	for(size_t k = 0; k < n; k++) {
		const char* p = string_get_cstr(s_rio_live[k]->file_name);
		size_t plen = strlen(p) + 1;
		arr[k].path = malloc(plen);
		if(!arr[k].path) {
			region_archive_free_logical_sizes(arr, k);
			return false;
		}
		memcpy(arr[k].path, p, plen);
		arr[k].bytes = s_rio_live[k]->rio_file_bytes;
	}
	*out_entries = arr;
	*out_count = n;
	return true;
}

void region_archive_free_logical_sizes(
	struct region_logical_size_entry* entries, size_t count) {
	if(!entries)
		return;
	for(size_t k = 0; k < count; k++)
		free(entries[k].path);
	free(entries);
}

uint64_t region_archive_chunk_job(const struct region_archive* ra, w_coord_t x,
								  w_coord_t z) {
	assert(ra);
	if(CHUNK_REGION_COORD(x) != ra->x || CHUNK_REGION_COORD(z) != ra->z)
		return 0;
	uint16_t index = (uint16_t)((x & (REGION_SIZE - 1))
								+ (z & (REGION_SIZE - 1)) * REGION_SIZE);
	for(size_t k = 0; k < ra->pending_count; k++)
		if(ra->pending_index[k] == index)
			return ra->cur_job;
	const struct region_io_op* op = rio_find_publish(ra, index, NULL);
	return op ? op->job : 0;
}

#ifdef CAVEWII_REGION_ARCHIVE_TEST
/* WII1 test seam: make `ra` look like its publication is in flight (the
 * helper owns it: io_state QUEUED) for `ms` milliseconds, then release it
 * from a helper thread exactly as a finished publication would (IDLE +
 * broadcast). region_io_wait callers block for that long; the map's path
 * must not call one. PC publications are synchronous in the test rigs, so a
 * real in-flight state cannot be produced by a save there. */
static struct { struct thread thread; struct region_archive* ra; unsigned ms; } s_test_busy;
static void* region_test_busy_release(void* ctx) {
	(void)ctx;
	thread_msleep(s_test_busy.ms);
	thread_mutex_lock(&s_io_lock);
	s_test_busy.ra->io_state = RIO_IDLE;
	thread_cond_broadcast(&s_io_idle);
	thread_mutex_unlock(&s_io_lock);
	return NULL;
}
bool region_archive_test_handle_busy(struct region_archive* ra, unsigned ms) {
	if(!ra || !region_io_start())
		return false;
	thread_mutex_lock(&s_io_lock);
	ra->io_state = RIO_QUEUED;
	thread_mutex_unlock(&s_io_lock);
	s_test_busy.ra = ra;
	s_test_busy.ms = ms;
	return thread_create(&s_test_busy.thread, region_test_busy_release, NULL, 64);
}
void region_archive_test_io_hold(bool hold) {
	if(!region_io_start())
		return;
	thread_mutex_lock(&s_io_lock);
	s_rio_hold = hold;
	thread_cond_broadcast(&s_io_wake);
	thread_mutex_unlock(&s_io_lock);
}
uint32_t region_archive_test_io_incomplete(void) {
	if(!s_io_started)
		return 0;
	thread_mutex_lock(&s_io_lock);
	uint32_t n = s_rio_incomplete;
	thread_mutex_unlock(&s_io_lock);
	return n;
}
#endif

static bool region_archive_commit_buffer(struct region_archive* ra,
									 w_coord_t x, w_coord_t z,
									 const struct buffer* res) {
	assert(ra && res && res->data);
	region_archive_assert_owner(ra);
	assert(CHUNK_REGION_COORD(x) == ra->x && CHUNK_REGION_COORD(z) == ra->z);
	/* CKPT-ORDER: the checkpoint's undo journal takes the stored record of
	 * this slot before anything of the new one exists (both sync and
	 * deferred IO modes). A refusal writes nothing, like any other failed
	 * commit. */
	if(s_undo_before_write && !s_undo_before_write(ra, x, z)) {
		ra->next_write_canonical = false;
		s_rio_steal_next = NULL;
		return false;
	}
	if(s_rio_enabled && s_overwrite_type == 2)
		return rio_commit_buffer(ra, x, z, res);
	/* Consume-once: region_archive_set_chunk arms this immediately before the
	 * call when the record it built is a canonical one. Every OTHER writer that
	 * reaches this function -- the legacy migrations, the wall-sign stamp, the
	 * raw tool commits -- leaves it false and therefore publishes a slot whose
	 * flag is cleared, which is the conservative direction. */
	bool canonical = ra->next_write_canonical;
	ra->next_write_canonical = false;
	journal_stat(RJ_PAYLOAD_BYTES, (uint32_t)res->len);
	FILE* f = ra->file;
	if(!f || res->len > SIZE_MAX - sizeof(uint32_t) - sizeof(uint8_t)
	   - (REGION_SECTOR_SIZE - 1))
		return false;

	/* A full batch publishes before this write joins it, so the pending list
	 * (and with it the reserved-old-range sweep and occupied_sorted's headroom)
	 * stays bounded. Done BEFORE the allocation below so the publish never sees
	 * a half-recorded delta. */
	if(ra->pending_count >= REGION_BATCH_MAX
	   && !region_publish_pending_at(ra, RP_OVERFLOW, false))
		return false;
	f = ra->file;
	if(!f)
		return false;

	uint32_t new_data_sectors = (uint32_t)(
		(res->len + sizeof(uint32_t) + sizeof(uint8_t) + REGION_SECTOR_SIZE - 1)
		/ REGION_SECTOR_SIZE);
	if(new_data_sectors == 0 || new_data_sectors > UINT8_MAX)
		return false;

	int rx = x & (REGION_SIZE - 1);
	int rz = z & (REGION_SIZE - 1);
	size_t index = (size_t)(rx + rz * REGION_SIZE);
	uint32_t old_data = ra->offsets[index];
	/* There is deliberately NO read of the on-disk header entry here any more
	 * (2026-09-10, Astra round 11). Until then every write began with a
	 * 4-byte fseek+fread of the committed entry "so an injected/real
	 * index-write failure restores that header rather than the logical
	 * zero" -- but since the journaled batch publication (ea0de5b3) the
	 * before-images a rollback restores come from the journal record's own
	 * sector reads (region_publish_journal / region_index_recover), and the
	 * value this read produced was never used again: only its SUCCESS gated
	 * the write. On the real Wii that read cost 57 ms/s at 42/256 (~7 ms
	 * per write, 34 ms/s single player) -- a server-thread libfat call that
	 * queued behind the helper's fsync for a value nobody consumed
	 * (journal-stats slot 27 measured it; stg41). A file that cannot be
	 * read at its header cannot be written at its payload either, so the
	 * gate it provided is the one file_overwrite_chunk provides anyway. */
	uint32_t new_offset = 0;
	bool pad = false;

	// The old payload remains occupied while choosing space. Consequently the
	// new record can never overwrite the only payload named by the live index.
	/* Suppressed claims are checked as BLOCKED RANGES rather than as an append
	 * floor. The floor version switched gap reuse off for the life of the
	 * handle after a single torn entry, so every rewrite appended and nothing
	 * was ever reclaimed -- the .mcr grew without bound for the rest of the
	 * session. Stepping around the reserved sectors keeps both properties: a
	 * preserved payload is never overwritten, and ordinary free space is still
	 * reused. */
	for(size_t k = 0; k < ra->occupied_index; k++) {
		uint32_t off1 = ra->occupied_sorted[k] >> 8;
		uint32_t sec1 = ra->occupied_sorted[k] & 0xFF;
		uint32_t end1 = off1 + sec1;

		if(k + 1 >= ra->occupied_index) {
			new_offset = end1;
			pad = true;
			break;
		}

		uint32_t off2 = ra->occupied_sorted[k + 1] >> 8;
		/* Same sanitize as the append branch below: a gap is usable only
		 * if the allocation would not be pushed out of it. Sharing one
		 * definition of "reserved" across both branches is the fix for the
		 * data-loss defect -- the gap search used to consult only the
		 * exact-range array while append also honoured the degraded floor,
		 * so a gap below the floor was handed out over preserved payload. */
		if(off2 >= end1 && off2 - end1 >= new_data_sectors
		   && region_sanitize_offset(ra, end1, new_data_sectors) == end1) {
			new_offset = end1;
			break;
		}
	}

	/* Appending past the last occupied entry must still clear any reserved
	 * range that sits beyond it (a past-EOF claim always does), plus the
	 * degraded floor used when the reserve list overflowed or a salvage
	 * flush failed. */
	if(pad)
		new_offset = region_sanitize_offset(ra, new_offset, new_data_sectors);

	bool success = new_offset >= 2 && new_offset <= 0xFFFFFFU
		&& region_sector_range_seekable(new_offset, new_data_sectors)
		&& new_data_sectors <= 0x1000000U - new_offset;
	uint32_t new_data = (new_offset << 8) | new_data_sectors;

#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(success && region_archive_test_should_fail(
					  REGION_ARCHIVE_TEST_FAIL_PAYLOAD_WRITE))
		success = false;
#endif
	ptime_t write_start = region_work_start();
	if(success
	   && !file_overwrite_chunk(f, (size_t)new_offset * REGION_SECTOR_SIZE,
								res->data, res->len, new_data_sectors, pad))
		success = false;

	/* The payload must reach the backing stream before the index can name it.
	 * The DURABLE half of that barrier moved to region_archive_publish_pending,
	 * which fsyncs once for the whole batch immediately before the first header
	 * sector is touched -- strictly the same ordering, paid once instead of per
	 * chunk. This flush keeps the stdio buffer honest (and is where the
	 * payload-flush failure injection still lives). */
	if(success && !region_archive_flush(f))
		success = false;
	region_journal_note_us(RJ_COMMIT_WRITE_US, write_start);
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(success && region_trace_armed())
		REGION_TRACE(RT_PAYLOAD, ra, new_data,
					 crc32((uint32_t)res->len, res->data, (uInt)res->len));
#endif
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(success && region_archive_test_should_fail(
					  REGION_ARCHIVE_TEST_FAIL_PAYLOAD_FLUSH))
		success = false;
#endif

	// Validate the complete candidate range set before touching the disk index.
	if(success) {
		uint32_t file_sectors;
		unsigned long file_bytes;
		/* JOIN THE BATCH -- BEFORE the validating rebuild, not after. The
		 * payload is on disk and ra->offsets is about to name it, but the
		 * ON-DISK index still names `old_data`, so from this point on that
		 * range must be reserved against every later write in the batch.
		 * rebuild_occupied_list is what installs that reservation, so the
		 * pending entry has to exist before it runs (the first cut recorded it
		 * afterwards, and the very next write in the batch was handed the
		 * still-live old range -- caught by
		 * test_region_index_journal_equiv's check_in_batch_old_range_reserved).
		 * A chunk written twice in one batch keeps its FIRST old value: that is
		 * the one the on-disk index holds, so it is both the journal's
		 * before-image contribution and the range that must stay reserved. */
		bool joined = false;
		for(size_t k = 0; k < ra->pending_count; k++)
			if(ra->pending_index[k] == (uint16_t)index) {
				joined = true;
				break;
			}
		/* Unreachable -- the top of this function publishes a full batch before
		 * the write begins, and nothing in between appends. Bounds-check it
		 * anyway: overrunning these arrays would be a silent memory
		 * corruption, and failing the write closed is the safe direction. */
		bool room = joined || ra->pending_count < REGION_BATCH_MAX;
		if(!joined && room) {
			ra->pending_index[ra->pending_count] = (uint16_t)index;
			ra->pending_old[ra->pending_count] = old_data;
			ra->pending_canon[ra->pending_count] = canonical;
			ra->pending_count++;
			/* S1: the FIRST delta of a job mints its id, which is what makes
			 * the id region_archive_save_job handed this caller a moment ago
			 * -- s_job_next, since the pending list was empty -- name the job
			 * this delta just joined. A write that adds no delta (the round-4
			 * identical-record short-circuit, or the failure unwind below)
			 * mints nothing, so the sampled id stays unminted and save_state
			 * answers PENDING for it, exactly as the epoch did. */
			if(!ra->cur_job)
				ra->cur_job = s_job_next++;
			ra->last_join_job = ra->cur_job;
		} else if(joined && room) {
			ra->last_join_job = ra->cur_job;
		}
		region_offset_store(ra, index, new_data);
		ptime_t rebuild_start = region_work_start();
		bool have_file_size
			= region_file_sector_count(f, &file_sectors, &file_bytes);
		bool validate_ok = true;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
		if(joined && region_archive_test_should_fail(
				REGION_ARCHIVE_TEST_FAIL_REBUILD_VALIDATION))
			validate_ok = false;
#endif
		/* Same short-circuit order as the condition it replaces (room, then
		 * the size read, then the rebuild); split out only to be timed. */
		bool rebuilt = room && have_file_size && validate_ok
			&& rebuild_occupied_list(ra, file_sectors, file_bytes, false);
		region_journal_note_us(RJ_REBUILD_US, rebuild_start);
		if(!rebuilt) {
			if(!joined && room)
				ra->pending_count--; /* undo THIS write's join only */
			region_offset_store(ra, index, old_data);
			if(have_file_size)
				rebuild_occupied_list(
					ra, file_sectors, file_bytes, false);
			success = false;
		} else if(joined) {
			/* Only a validated replacement can change the certificate for the
			 * pending offset. A failed rebuild retains the prior record. */
			for(size_t k = 0; k < ra->pending_count; k++)
				if(ra->pending_index[k] == (uint16_t)index)
					ra->pending_canon[k] = canonical;
		}
	}

	if(!success) {
		// Keep the in-memory allocator on the old committed view. Nothing on
		// disk was changed -- the index publish had not run yet -- so this is
		// the whole rollback. The old payload was never reused.
		region_offset_store(ra, index, old_data);
		clearerr(f);
		uint32_t file_sectors;
		unsigned long file_bytes;
		if(region_file_sector_count(f, &file_sectors, &file_bytes))
			rebuild_occupied_list(ra, file_sectors, file_bytes, false);
	}
	/* No batch open -> this write IS the batch (every non-batched caller:
	 * tools, migrations, death-drop recovery, the checkpoint paths). Publishing
	 * here keeps their semantics -- and their failure injections -- exactly as
	 * they were, just with two fewer fsyncs and without the success-path
	 * re-verify. */
	if(!ra->batch_open && !region_publish_pending_at(ra, RP_IMMEDIATE, false))
		success = false;
	return success;
}

// Five Level byte arrays total 82176 bytes for a 16x16x128 chunk.
// Tag/name overhead and ordinary tile entities fit in the extra 4096 bytes.
// Serialization borrows a reusable strict MEM2 slab; larger valid payloads
// grow in fixed steps, preserving the exact dump bytes and tag order.
#define REGION_CHUNK_NBT_SIZE_HINT                                           \
	(CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT                                  \
	 + 3 * (CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2)                      \
	 + CHUNK_SIZE * CHUNK_SIZE + 4096)

#define REGION_ENCODE_CACHE_SLOTS 2u
/* R22 T2: configured before worlds open; tests switch with live caches to
 * prove codec isolation. Beta RegionFile type 2 uses InflaterInputStream. */
static int s_save_zlib_level = 6;
void region_archive_save_zlib_level_configure(int level) {
	s_save_zlib_level = level >= 1 && level <= 6 ? level : 6;
}

static struct buffer region_payload_compress(struct buffer input) {
    return nbt_compress_binary_level(input.data, input.len, STRAT_INFLATE,
        s_save_zlib_level);
}
static struct buffer region_payload_dump(const nbt_node* tree) {
    struct buffer input = nbt_dump_binary_pooled(tree, REGION_CHUNK_NBT_SIZE_HINT);
    if(!input.data) return BUFFER_INIT;
    struct buffer output = region_payload_compress(input);
    int codec_errno = errno;
    buffer_free(&input); errno = codec_errno;
    return output;
}
/* region_payload_dump, handing the serialized input back to the caller.
 * Same bytes: nbt_dump_compressed_hint IS nbt_dump_binary_hint followed by
 * __compress (= nbt_compress_binary), which region_payload_compress calls at
 * the default level; other levels already take exactly this two-step path. */
static struct buffer region_payload_dump_keep(const nbt_node* tree,
	struct buffer* kept) {
	*kept = nbt_dump_binary_pooled(tree, REGION_CHUNK_NBT_SIZE_HINT);
	if(!kept->data) return BUFFER_INIT;
	struct buffer output = region_payload_compress(*kept);
	return output;
}
#define REGION_ENCODE_CACHE_COMPRESSED_MAX 16384u
#define REGION_ENCODE_PREFIX 81920u
#define REGION_ENCODE_ZLIB_BUDGET (900u * 1024u)
struct region_encode_cache {
	struct {
		uint8_t *input, *output, *prefix_output;
		size_t input_n, output_n, prefix_output_n;
		z_stream prefix;
		bool prefix_live;
		int level;
	} slot[REGION_ENCODE_CACHE_SLOTS];
	unsigned next;
	uint32_t hits, misses, prefix_hits;
	size_t zlib_bytes;
	/* g9-savemiss-1009 read-back memo: the exact UNCOMPRESSED serialized
	 * bytes of the record this cache last wrote (or proved unchanged) for
	 * archive `rb_ra` entry `rb_index` == `rb_value`. Valid only while the
	 * archive still carries the same nonzero watch token and no save/IO
	 * failure happened since (`rb_fail`). inflate(stored) == these bytes. */
	uint8_t* rb;
	size_t rb_n, rb_cap;
	const struct region_archive* rb_ra;
	uint32_t rb_token;
	uint32_t rb_value, rb_fail, rb_hits, rb_arms;
	uint16_t rb_index;
};

/* All retained AND working codec states use the strict MEM2 carve. A shared
 * byte budget bounds deflateCopy's transient third state as well. Header
 * alignment preserves malloc's alignment contract, including long double. */
union region_codec_alloc_header { long double align; size_t bytes; };
static voidpf region_codec_alloc(voidpf opaque, uInt items, uInt size) {
	struct region_encode_cache* c = opaque;
	if(size && (size_t)items > (SIZE_MAX - sizeof(union region_codec_alloc_header)) / size)
		return NULL;
	size_t bytes = (size_t)items * size + sizeof(union region_codec_alloc_header);
	if(bytes > REGION_ENCODE_ZLIB_BUDGET - c->zlib_bytes) return NULL;
	union region_codec_alloc_header* p = mem2_alloc_strict_tagged(bytes, MEM2_T_REGION);
	if(!p) return NULL;
	p->bytes = bytes; c->zlib_bytes += bytes;
	return p + 1;
}
static void region_codec_free(voidpf opaque, voidpf data) {
	if(!data) return;
	struct region_encode_cache* c = opaque;
	union region_codec_alloc_header* p = (union region_codec_alloc_header*)data - 1;
	size_t bytes = p->bytes;
	assert(c->zlib_bytes >= bytes);
	c->zlib_bytes -= bytes;
	mem2_free_sized(p, bytes);
}

static void region_encode_cache_slot_free(struct region_encode_cache* c,
	unsigned k) {
	/* An intentionally unfinished prefix returns Z_DATA_ERROR from End;
	 * it still frees every allocation. A failed Copy may alias its source
	 * state, so prefix_live is set ONLY after a successful Copy. */
	if(c->slot[k].prefix_live) (void)deflateEnd(&c->slot[k].prefix);
	if(c->slot[k].prefix_output)
		mem2_free_sized(c->slot[k].prefix_output, c->slot[k].prefix_output_n);
	if(c->slot[k].input) mem2_free_sized(c->slot[k].input, c->slot[k].input_n);
	if(c->slot[k].output) mem2_free_sized(c->slot[k].output, c->slot[k].output_n);
	memset(&c->slot[k], 0, sizeof c->slot[k]);
}
void region_archive_encode_cache_free(struct region_encode_cache** cache) {
	if(!*cache) return;
	for(unsigned k = 0; k < REGION_ENCODE_CACHE_SLOTS; k++)
		region_encode_cache_slot_free(*cache, k);
	if((*cache)->rb) mem2_free_sized((*cache)->rb, (*cache)->rb_cap);
	assert(!(*cache)->zlib_bytes);
	free(*cache);
	*cache = NULL;
}
void region_archive_encode_cache_stats(const struct region_encode_cache* c,
	uint32_t out[4]) {
	memset(out, 0, 4 * sizeof *out);
	if(!c) return;
	out[0] = c->hits; out[1] = c->misses;
	out[2] = (uint32_t)c->zlib_bytes; out[3] = c->prefix_hits;
	for(unsigned k = 0; k < REGION_ENCODE_CACHE_SLOTS; k++)
		out[2] += (uint32_t)(c->slot[k].input_n + c->slot[k].output_n + c->slot[k].prefix_output_n);
	out[2] += (uint32_t)c->rb_cap;
}
void region_archive_encode_cache_readback_stats(
	const struct region_encode_cache* c, uint32_t out[2]) {
	out[0] = c ? c->rb_hits : 0;
	out[1] = c ? c->rb_arms : 0;
}

static bool region_readback_watching(const struct region_encode_cache* c,
	const struct region_archive* ra, size_t index) {
	return c->rb_token && c->rb_ra == ra && c->rb_index == index
		&& __atomic_load_n(&ra->rb_token, __ATOMIC_ACQUIRE) == c->rb_token;
}
/* Disarm, keeping the allocation for the next arm. */
static void region_readback_disarm(struct region_encode_cache* c) {
	c->rb_token = 0; c->rb_ra = NULL; c->rb_n = 0;
}
/* After a successful commit (or a proved-unchanged skip) whose stored record
 * decompresses to exactly `bytes`: watch this entry. OOM only disarms. */
static void region_readback_arm(struct region_encode_cache* c,
	struct region_archive* ra, size_t index, const struct buffer* bytes) {
	region_readback_disarm(c);
	if(!bytes->data || !bytes->len) return;
	if(c->rb_cap < bytes->len) {
		if(c->rb) mem2_free_sized(c->rb, c->rb_cap);
		c->rb = mem2_alloc_strict_tagged(bytes->len, MEM2_T_REGION);
		c->rb_cap = c->rb ? bytes->len : 0;
		if(!c->rb) return;
	}
	memcpy(c->rb, bytes->data, bytes->len);
	c->rb_n = bytes->len;
	c->rb_ra = ra;
	c->rb_index = (uint16_t)index;
	c->rb_value = ra->offsets[index];
	c->rb_fail = __atomic_load_n(&s_rb_fail_epoch, __ATOMIC_RELAXED);
	c->rb_token = s_rb_token_next++;
	if(!s_rb_token_next) s_rb_token_next = 1; /* zero means "no watch"; skip it on wrap */
	ra->rb_index = (uint16_t)index;
	__atomic_store_n(&ra->rb_token, c->rb_token, __ATOMIC_RELEASE);
	c->rb_arms++;
}
/* The read-back, served from the memo when -- and only when -- the archive
 * entry still names the very record whose uncompressed bytes we hold:
 * same handle instance (token), same entry and value, no index change since
 * (every store clears the token), no failure anywhere since, a healthy
 * stream. The memo bytes stay immutable until the original tree is freed,
 * before disarm/re-arm below. Borrow its exact scope image for preflight.
 * NULL = use the disk path. */
static nbt_node* region_readback_memo(struct region_encode_cache* c,
	struct region_archive* ra, w_coord_t x, w_coord_t z, size_t index) {
	if(!c || !c->rb_token || c->rb_ra != ra || c->rb_index != index
	   || __atomic_load_n(&ra->rb_token, __ATOMIC_ACQUIRE) != c->rb_token
	   || ra->rb_index != index || ra->offsets[index] != c->rb_value
	   || c->rb_fail != __atomic_load_n(&s_rb_fail_epoch, __ATOMIC_RELAXED)
	   || !ra->file || ferror(ra->file) || ra->io_failed || ra->publish_blocked
	   || ra->rio_dead_seen || ra->rio_disk_dead || ra->rio_poison_job)
		return NULL;
	tps_note(region_tps_observe, TPS_ENTER, TPS_REGION_PARSE);
	ptime_t parse_start = region_work_start();
	nbt_node* chunk = nbt_parse_borrowed(c->rb, c->rb_n);
	region_work_end(1, parse_start);
	tps_note(region_tps_observe, TPS_LEAVE, TPS_REGION_PARSE);
	if(!chunk) return NULL; /* OOM: the ordinary read decides */
	nbt_node* n_x = nbt_find_by_path(chunk, ".Level.xPos");
	nbt_node* n_z = nbt_find_by_path(chunk, ".Level.zPos");
	if(!n_x || !n_z || n_x->type != TAG_INT || n_z->type != TAG_INT
	   || n_x->payload.tag_int != x || n_z->payload.tag_int != z) {
		nbt_free(chunk);
		return NULL;
	}
	c->rb_hits++;
	return chunk;
}

/* Same method/window/memLevel/strategy and 4096-byte output calls as
 * nbt_loading.c; the configured level is part of the reuse key.
 * NO_FLUSH leaves the prefix's pending block/lookahead intact;
 * copying that complete state then finishing the CURRENT suffix is equal to
 * deflating the complete CURRENT input. No new block boundary/dictionary or
 * codec parameter is introduced. See test_g9_checkpoint_encode_equiv.
 * The 80 KiB split is an internal codec boundary, not an NBT semantic key:
 * every prefix byte must match, and all remaining bytes are encoded anew. */
static struct buffer region_checkpoint_compress(struct buffer input,
	struct region_encode_cache* c) {
	if(!c || input.len < REGION_ENCODE_PREFIX || input.len > REGION_CHUNK_NBT_SIZE_HINT)
		return region_payload_compress(input);
	unsigned k;
	for(k = 0; k < REGION_ENCODE_CACHE_SLOTS; k++)
		if(c->slot[k].prefix_live && c->slot[k].level == s_save_zlib_level && c->slot[k].input
		   && !memcmp(input.data, c->slot[k].input, REGION_ENCODE_PREFIX)) break;
	const bool hit = k < REGION_ENCODE_CACHE_SLOTS;
	z_stream stream = {0};
	struct buffer output = buffer_pool_acquire(compressBound(input.len) + 4096u);
	if(!output.data) return (errno = NBT_EMEM), BUFFER_INIT;
	if(hit) {
		if(deflateCopy(&stream, &c->slot[k].prefix) != Z_OK) {
			buffer_free(&output); return region_payload_compress(input);
		}
		if(buffer_append(&output, c->slot[k].prefix_output, c->slot[k].prefix_output_n)) {
			(void)deflateEnd(&stream); buffer_free(&output);
			return region_payload_compress(input);
		}
	} else {
		k = c->next;
		region_encode_cache_slot_free(c, k); /* make room BEFORE the working state */
		stream.zalloc = region_codec_alloc; stream.zfree = region_codec_free; stream.opaque = c;
		if(deflateInit2(&stream, s_save_zlib_level, Z_DEFLATED, 15, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
			buffer_free(&output); return region_payload_compress(input);
		}
		stream.next_in = input.data; stream.avail_in = REGION_ENCODE_PREFIX;
		do {
			if(buffer_reserve(&output, output.len + 4096)) goto failed;
			stream.next_out = output.data + output.len; stream.avail_out = 4096;
			int status = deflate(&stream, Z_NO_FLUSH);
			output.len += 4096 - stream.avail_out;
			if(status != Z_OK) goto failed;
		} while(stream.avail_in || !stream.avail_out);
		if(output.len <= REGION_ENCODE_CACHE_COMPRESSED_MAX
		   && deflateCopy(&c->slot[k].prefix, &stream) == Z_OK) {
			c->slot[k].prefix_live = true;
			c->slot[k].level = s_save_zlib_level;
			c->slot[k].prefix_output = mem2_alloc_strict_tagged(output.len, MEM2_T_REGION);
			if(c->slot[k].prefix_output) {
				memcpy(c->slot[k].prefix_output, output.data, output.len);
				c->slot[k].prefix_output_n = output.len;
			} else region_encode_cache_slot_free(c, k);
		}
	}
	stream.next_in = input.data + REGION_ENCODE_PREFIX;
	stream.avail_in = (uInt)(input.len - REGION_ENCODE_PREFIX);
	for(;;) {
		if(buffer_reserve(&output, output.len + 4096)) goto failed;
		stream.next_out = output.data + output.len; stream.avail_out = 4096;
		int status = deflate(&stream, Z_FINISH);
		output.len += 4096 - stream.avail_out;
		if(status == Z_STREAM_END) break;
		if(status != Z_OK || stream.avail_out == 4096) goto failed;
	}
	(void)deflateEnd(&stream);
	if(hit) { c->hits++; c->prefix_hits++; }
	else c->misses++;
	/* Keep the prefix state with its complete exact input. Refresh a hit's
	 * whole-output shortcut too: changing furnace/entity tails then become
	 * exact hits if repeated. Allocation failure discards only the memo. */
	if(output.len <= REGION_ENCODE_CACHE_COMPRESSED_MAX) {
		if(c->slot[k].input) mem2_free_sized(c->slot[k].input, c->slot[k].input_n);
		if(c->slot[k].output) mem2_free_sized(c->slot[k].output, c->slot[k].output_n);
		c->slot[k].input = NULL; c->slot[k].output = NULL;
		c->slot[k].input_n = c->slot[k].output_n = 0;
		uint8_t* key = mem2_alloc_strict_tagged(input.len, MEM2_T_REGION);
		uint8_t* value = mem2_alloc_strict_tagged(output.len, MEM2_T_REGION);
		if(key && value) {
			memcpy(key, input.data, input.len); memcpy(value, output.data, output.len);
			c->slot[k].input = key; c->slot[k].input_n = input.len;
			c->slot[k].output = value; c->slot[k].output_n = output.len;
			c->next = (k + 1) % REGION_ENCODE_CACHE_SLOTS;
		} else {
			if(key) mem2_free_sized(key, input.len);
			if(value) mem2_free_sized(value, output.len);
			region_encode_cache_slot_free(c, k);
		}
	} else region_encode_cache_slot_free(c, k);
	struct buffer owned = buffer_clone_exact(&output);
	buffer_free(&output);
	errno = owned.data ? NBT_OK : NBT_EMEM;
	return owned;
failed:
	(void)deflateEnd(&stream);
	buffer_free(&output);
	if(!hit) region_encode_cache_slot_free(c, k);
	return region_payload_compress(input);
}

/* Complete serialized-input comparison, not a hash/revision certificate.
 * It includes every tag, coordinate, entity/item byte, and preserved import
 * subtree. Misses use the selected level with the same deflate framing.
 * A hit returns a NEW owned buffer, so deferred IO/retiring never borrow a
 * cache allocation. OOM in ANY optional cache allocation falls back to the
 * ordinary codec; no save or durability boundary is suppressed. */
static struct buffer region_checkpoint_encode(const nbt_node* tree,
	const struct buffer* serialized, struct region_encode_cache** cache,
	struct buffer* kept) {
	/* The preservation no-op check already serialized this exact tree. Its
	 * owned candidate stays live through compression; only a fresh dump here
	 * is ours to release. Never serialize the same tree twice in one save. */
	struct buffer input = serialized ? *serialized
		: nbt_dump_binary_pooled(tree, REGION_CHUNK_NBT_SIZE_HINT);
	if(!input.data) return BUFFER_INIT;
	if(!*cache) *cache = calloc(1, sizeof **cache);
	struct region_encode_cache* c = *cache;
	if(c) for(unsigned k = 0; k < REGION_ENCODE_CACHE_SLOTS; k++) {
		if(c->slot[k].level != s_save_zlib_level || !c->slot[k].input || input.len != c->slot[k].input_n
		   || memcmp(input.data, c->slot[k].input, input.len)) continue;
		uint8_t* copy = malloc(c->slot[k].output_n);
		if(!copy) break; /* ordinary codec remains available */
		memcpy(copy, c->slot[k].output, c->slot[k].output_n);
		struct buffer output = {copy, c->slot[k].output_n, c->slot[k].output_n, 0};
		c->hits++;
		if(!serialized) *kept = input;
		errno = NBT_OK;
		return output;
	}
	struct buffer output = region_checkpoint_compress(input, c);
	const int codec_errno = errno;
	if(!serialized) *kept = input; /* caller frees after the commit */
	errno = codec_errno;
	return output;
}

bool region_archive_set_blocks(struct region_archive* ra, w_coord_t x,
							   w_coord_t z, struct server_chunk* sc,
							   const struct chunk_tile_entities* te) {
	return region_archive_set_chunk(ra, x, z, sc, te, NULL);
}

/* Observer-only exact comparison. The prior commit already flushed its
 * payload/index. Reuse the owner-thread FILE; no open/allocation, no test-I/O
 * failpoint consumption, no archive/cache mutations. Restore stream position.
 * Unreadable or unseekable evidence is UNKNOWN, never unchanged. */
static void region_census_compare_file(struct region_archive* ra,
	w_coord_t x, w_coord_t z, struct tps_save_input* in);
static void region_census_compare(struct region_archive* ra, w_coord_t x,
	w_coord_t z, struct tps_save_input* in) {
	/* G9 R19: observer-only; let the worker finish this handle first. */
	if(s_rio_enabled) {
		rio_wait_handle(ra);
		rio_reconcile(ra);
	}
	region_census_compare_file(ra, x, z, in);
}
static void region_census_compare_file(struct region_archive* ra,
	w_coord_t x, w_coord_t z, struct tps_save_input* in) {
	uint32_t entry = ra->offsets[(x & (REGION_SIZE - 1))
		+ (z & (REGION_SIZE - 1)) * REGION_SIZE];
	uint32_t offset = entry >> 8, sectors = entry & 255;
	if(!CHUNK_EXISTS(offset, sectors) || ferror(ra->file) || feof(ra->file)
	   || offset > (uint32_t)(LONG_MAX / REGION_SECTOR_SIZE)) return;
	long position = ftell(ra->file);
	if(position < 0) return;
	uint8_t scratch[512];
	bool known = false, equal = false;
	if(!fseek(ra->file, (long)offset * REGION_SECTOR_SIZE, SEEK_SET)
	   && fread(scratch, 1, 5, ra->file) == 5) {
		uint32_t length = conv_u32_native(scratch);
		if(length >= 2 && length <= sectors * REGION_SECTOR_SIZE - 4 && scratch[4] == 2) {
			known = true;
			equal = (size_t)length - 1 == in->length;
			const uint8_t* bytes = in->bytes;
			for(size_t pos = 0; equal && pos < in->length;) {
				size_t n = in->length - pos;
				if(n > sizeof(scratch)) n = sizeof(scratch);
				if(fread(scratch, 1, n, ra->file) != n) { known = equal = false; break; }
				equal = !memcmp(scratch, bytes + pos, n);
				pos += n;
			}
		}
	}
	/* Preserve pre-existing errors by refusing them above; clear only errors
	 * caused by this observer's own read. Commit always seeks independently. */
	clearerr(ra->file);
	if(fseek(ra->file, position, SEEK_SET)) known = equal = false;
	clearerr(ra->file);
	in->known = known;
	in->equal = equal;
}

/* An all-zero reserved record has no NBT to preserve. This is the existing
 * region allocator's uninitialized-sector case, not a corrupt imported save. */
static bool region_record_is_zero_file(struct region_archive* ra,int x,int z,
	FILE* file);
static bool region_record_is_zero(struct region_archive* ra,int x,int z) {
	/* G9 R19: a record this layer queued is a framed zlib record, never an
	 * all-zero range; otherwise read its reserved range independently. */
	uint32_t value=ra->offsets[(x & (REGION_SIZE-1))+(z & (REGION_SIZE-1))*REGION_SIZE];
	if(s_rio_enabled && rio_find_write(ra, value)) return false;
	FILE* file = rio_record_file(ra, value >> 8,
		(size_t)(value & 255) * REGION_SECTOR_SIZE);
	bool zero = file && region_record_is_zero_file(ra, x, z, file);
	if(!rio_record_file_close(ra, file))
		zero = false;
	return zero;
}
static bool region_record_is_zero_file(struct region_archive* ra,int x,int z,
	FILE* file) {
	uint32_t entry=ra->offsets[(x & (REGION_SIZE-1))+(z & (REGION_SIZE-1))*REGION_SIZE];
	size_t remaining=(entry & 255)*REGION_SECTOR_SIZE;
	if(!remaining || fseek(file,(long)(entry>>8)*REGION_SECTOR_SIZE,SEEK_SET)) return false;
	uint8_t bytes[512];
	while(remaining) {
		size_t amount=remaining<sizeof(bytes)?remaining:sizeof(bytes);
		if(fread(bytes,1,amount,file)!=amount) return false;
		for(size_t k=0;k<amount;k++) if(bytes[k]) return false;
		remaining-=amount;
	}
	return true;
}

/* save-enc-1030: locate the 8 payload bytes of the root's .Level.LastUpdate
 * TAG_LONG inside an uncompressed chunk NBT image (big-endian, bounds-checked
 * against `len`). Used only by the no-op save compare, so a chunk whose
 * content is unchanged except for the stamp keeps its stored record. Any
 * malformed or unexpected shape answers "not found", which only makes that
 * compare report "changed" -- the safe direction (the save is written). */
#define REGION_LU_MAX_DEPTH 64u
static bool region_lu_need(size_t len, size_t pos, size_t n) {
	return pos <= len && n <= len - pos;
}
static uint32_t region_lu_be32(const unsigned char* b) {
	return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16)
		| ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}
static bool region_lu_skip_payload(const unsigned char* b, size_t len,
								   size_t* pos, uint8_t type, unsigned depth);
static bool region_lu_skip_compound(const unsigned char* b, size_t len,
									size_t* pos, unsigned depth) {
	for(;;) {
		if(!region_lu_need(len, *pos, 1))
			return false;
		uint8_t type = b[(*pos)++];
		if(type == TAG_INVALID)
			return true;
		if(!region_lu_need(len, *pos, 2))
			return false;
		size_t name = ((size_t)b[*pos] << 8) | b[*pos + 1];
		*pos += 2;
		if(!region_lu_need(len, *pos, name))
			return false;
		*pos += name;
		if(!region_lu_skip_payload(b, len, pos, type, depth + 1))
			return false;
	}
}
static bool region_lu_skip_payload(const unsigned char* b, size_t len,
								   size_t* pos, uint8_t type, unsigned depth) {
	if(depth > REGION_LU_MAX_DEPTH)
		return false;
	size_t width = 0;
	switch(type) {
	case TAG_BYTE: width = 1; break;
	case TAG_SHORT: width = 2; break;
	case TAG_INT: case TAG_FLOAT: width = 4; break;
	case TAG_LONG: case TAG_DOUBLE: width = 8; break;
	case TAG_BYTE_ARRAY: case TAG_INT_ARRAY: case TAG_LONG_ARRAY: {
		if(!region_lu_need(len, *pos, 4))
			return false;
		uint32_t count = region_lu_be32(b + *pos);
		*pos += 4;
		size_t unit = type == TAG_BYTE_ARRAY ? 1 : type == TAG_INT_ARRAY ? 4 : 8;
		if(count > INT32_MAX || (size_t)count > (len - *pos) / unit)
			return false;
		*pos += (size_t)count * unit;
		return true;
	}
	case TAG_STRING: {
		if(!region_lu_need(len, *pos, 2))
			return false;
		width = 2 + (((size_t)b[*pos] << 8) | b[*pos + 1]);
		break;
	}
	case TAG_LIST: {
		if(!region_lu_need(len, *pos, 5))
			return false;
		uint8_t child = b[*pos];
		uint32_t count = region_lu_be32(b + *pos + 1);
		*pos += 5;
		if(count > INT32_MAX)
			return false;
		for(uint32_t k = 0; k < count; k++)
			if(!region_lu_skip_payload(b, len, pos, child, depth + 1))
				return false;
		return true;
	}
	case TAG_COMPOUND:
		return region_lu_skip_compound(b, len, pos, depth);
	default:
		return false;
	}
	if(!region_lu_need(len, *pos, width))
		return false;
	*pos += width;
	return true;
}
static bool region_lu_find(const unsigned char* b, size_t len, size_t* out) {
	size_t pos = 0;
	if(!b || !region_lu_need(len, pos, 3) || b[0] != TAG_COMPOUND)
		return false;
	pos = 3 + (((size_t)b[1] << 8) | b[2]);
	for(;;) {
		if(!region_lu_need(len, pos, 1))
			return false;
		uint8_t type = b[pos++];
		if(type == TAG_INVALID || !region_lu_need(len, pos, 2))
			return false;
		size_t name = ((size_t)b[pos] << 8) | b[pos + 1];
		pos += 2;
		if(!region_lu_need(len, pos, name))
			return false;
		bool level = type == TAG_COMPOUND && name == 5
			&& !memcmp(b + pos, "Level", 5);
		pos += name;
		if(!level) {
			if(!region_lu_skip_payload(b, len, &pos, type, 1))
				return false;
			continue;
		}
		for(;;) {
			if(!region_lu_need(len, pos, 1))
				return false;
			uint8_t t = b[pos++];
			if(t == TAG_INVALID || !region_lu_need(len, pos, 2))
				return false;
			size_t n = ((size_t)b[pos] << 8) | b[pos + 1];
			pos += 2;
			if(!region_lu_need(len, pos, n))
				return false;
			bool hit = t == TAG_LONG && n == 10
				&& !memcmp(b + pos, "LastUpdate", 10);
			pos += n;
			if(hit) {
				if(!region_lu_need(len, pos, 8))
					return false;
				*out = pos;
				return true;
			}
			if(!region_lu_skip_payload(b, len, &pos, t, 2))
				return false;
		}
	}
}
/* The two images are the same record except, at most, the LastUpdate stamp. */
static bool region_lu_equal_except(const unsigned char* a,
								   const unsigned char* b, size_t len,
								   size_t* offset) {
	size_t oa, ob;
	if(!region_lu_find(a, len, &oa) || !region_lu_find(b, len, &ob)
	   || oa != ob)
		return false;
	*offset = oa;
	return !memcmp(a, b, oa)
		&& !memcmp(a + oa + 8, b + oa + 8, len - oa - 8);
}
static void region_lu_set(nbt_node* root, int64_t value) {
	nbt_node* level = nbt_find_by_path(root, ".Level");
	nbt_node* lu = level && level->type == TAG_COMPOUND
		? item_nbt_child(level, "LastUpdate") : NULL;
	if(lu && lu->type == TAG_LONG)
		lu->payload.tag_long = value;
}

static bool region_archive_set_chunk_body(struct region_archive* ra,
										  w_coord_t x, w_coord_t z,
										  struct server_chunk* sc,
										  const struct chunk_tile_entities* te,
										  const struct chunk_entities* entities,
										  struct buffer* out_record,
										  struct region_encode_cache** cache,
										  struct region_encode_cache** memo);
/* SAVE-ON-CARVE-EMPTY: the whole save -- read-back, dump, deflate, record --
 * runs inside the save scope, so every cNBT pool buffer and the codec state
 * it needs come from the save reserve, never from the display-list carve.
 * The scope is exclusive: saves are serialized on the region owner thread
 * (region_archive_assert_owner); a save on another thread that cannot take it
 * (or any save with no reserve held) runs the plain carve path as before.
 * Guaranteed in the default mode. In deferred-I/O mode (off by default) the
 * I/O worker's background level.dat write may hold the scope at the moment a
 * chunk save starts; that one chunk save then takes the plain carve path. */
static bool region_archive_set_chunk_impl(struct region_archive* ra,
										  w_coord_t x, w_coord_t z,
										  struct server_chunk* sc,
										  const struct chunk_tile_entities* te,
										  const struct chunk_entities* entities,
										  struct buffer* out_record,
										  struct region_encode_cache** cache,
										  struct region_encode_cache** memo) {
	const bool scoped = nbt_save_scope_begin();
	bool ok = region_archive_set_chunk_body(ra, x, z, sc, te, entities,
		out_record, cache, memo);
	if(scoped) nbt_save_scope_end();
	return ok;
}
static bool region_archive_set_chunk_body(struct region_archive* ra,
										  w_coord_t x, w_coord_t z,
										  struct server_chunk* sc,
										  const struct chunk_tile_entities* te,
										  const struct chunk_entities* entities,
										  struct buffer* out_record,
										  struct region_encode_cache** cache,
										  struct region_encode_cache** memo) {
	assert(ra && sc);
	ra->last_save_recovered = false;
	region_archive_assert_owner(ra);
	assert(CHUNK_REGION_COORD(x) == ra->x && CHUNK_REGION_COORD(z) == ra->z);
	(void)region_io_wait(ra, false);
	rio_reconcile(ra);
	const char* failure_stage = NULL;

	// early exit
	if(!ra->file) {
		fprintf(stderr,
				"[region_save] result=fail chunk=(%d,%d) stage=file_closed\n",
				(int)x, (int)z);
		region_save_failure_note("file_closed"); /* review fix (6) */
		return false;
	}

	struct nbt_list root_list_sentinel = (struct nbt_list) {
		.data = NULL,
	};
	struct nbt_list level_list_sentinel = (struct nbt_list) {
		.data = NULL,
	};
	// DUMP-ONLY TREE -- every node below is stack/compound-literal memory that
	// shares NOTHING with the heap; the tree must NEVER be passed to
	// nbt_free/nbt_free_list/nbt_clone (the sibling fork double-freed exactly
	// this shape). One sentinel per empty list -- sharing one node between two
	// lists is the aliasing pattern that turns a future free into a double-free.
	/* save-enc-1030: an empty list's element type is 1 (TAG_BYTE), exactly as
	 * Beta NBTTagList.writeTagContents writes every empty list
	 * [McBetaCpp/srcorigjava NBTTagList.java:25-31]; cNBT dumps an empty list
	 * with its sentinel's type. */
	struct nbt_list empty_entities_sentinel = (struct nbt_list) {
		.data = &(nbt_node) {.type = TAG_BYTE},
	};
	struct nbt_list empty_tile_entities_sentinel = (struct nbt_list) {
		.data = &(nbt_node) {.type = TAG_BYTE},
	};
	/* save-enc-1030: Beta ChunkLoader.storeChunkInCompound stamps every chunk
	 * it writes with setLong("LastUpdate", world.getWorldTime())
	 * [McBetaCpp/srcorigjava ChunkLoader.java:140]. The time rides the entity
	 * snapshot; a snapshot without it (NULL, tests, tools) keeps the old
	 * behaviour: 0 for a new record, the stored value on a re-save. */
	bool stamp_time = entities && entities->has_world_time;
	int64_t last_update = stamp_time ? entities->world_time : 0;

	INIT_LIST_HEAD(&root_list_sentinel.entry);
	INIT_LIST_HEAD(&level_list_sentinel.entry);
	INIT_LIST_HEAD(&empty_entities_sentinel.entry);
	INIT_LIST_HEAD(&empty_tile_entities_sentinel.entry);

	nbt_node root = (nbt_node) {
		.type = TAG_COMPOUND,
		.name = "",
		.payload.tag_compound = &root_list_sentinel,
	};

	nbt_node level = (nbt_node) {
		.type = TAG_COMPOUND,
		.name = "Level",
		.payload.tag_compound = &level_list_sentinel,
	};

	struct nbt_list root_list = (struct nbt_list) {
		.data = &level,
	};

	list_add_head(&root_list.entry, &root_list_sentinel.entry);

	// Populate TileEntities from the caller's chests/signs (NULL/empty keeps the
	// empty list, the prior behaviour). The arena holds the nodes -- freed after
	// nbt_dump_compressed consumes the tree below.
	void* te_arena = NULL;
	struct nbt_list* te_sentinel
		= te ? tile_entities_build(te, x, z, &te_arena) : NULL;
	// Shared every-kind predicate: a hand-rolled enumeration here omitted
	// dispensers (D12), so a dispenser-ONLY chunk whose codec build failed was
	// indistinguishable from a genuinely empty one and got COMMITTED with an
	// empty TileEntities list -- wiping the contents from disk instead of
	// failing the save.
	bool te_nonempty = tile_entities_any(te);
	if(te_nonempty && !te_sentinel) {
		tile_entities_build_free(te_arena);
		fprintf(stderr,
				"[region_save] result=fail chunk=(%d,%d) stage=tile_entity_build\n",
				(int)x, (int)z);
		region_save_failure_note("tile_entity_build"); /* review fix (6) */
		return false;
	}
	void* entity_arena = NULL;
	struct nbt_list* entity_sentinel
		= entities ? chunk_entities_build(entities, &entity_arena) : NULL;
	if(entities && entities->count > 0 && !entity_sentinel) {
		tile_entities_build_free(te_arena);
		fprintf(stderr,
				"[region_save] result=fail chunk=(%d,%d) stage=entity_build\n",
				(int)x, (int)z);
		region_save_failure_note("entity_build"); /* review fix (6) */
		return false;
	}

	nbt_node level_list_nodes[] = {
		{
			.type = TAG_BYTE_ARRAY,
			.name = "Blocks",
			.payload.tag_byte_array.data = sc->ids,
			.payload.tag_byte_array.length
			= CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT,
		},
		{
			.type = TAG_BYTE_ARRAY,
			.name = "Data",
			.payload.tag_byte_array.data = sc->metadata,
			.payload.tag_byte_array.length
			= CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2,
		},
		{
			.type = TAG_BYTE_ARRAY,
			.name = "SkyLight",
			.payload.tag_byte_array.data = sc->lighting_sky,
			.payload.tag_byte_array.length
			= CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2,
		},
		{
			.type = TAG_BYTE_ARRAY,
			.name = "BlockLight",
			.payload.tag_byte_array.data = sc->lighting_torch,
			.payload.tag_byte_array.length
			= CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT / 2,
		},
		{
			.type = TAG_BYTE_ARRAY,
			.name = "HeightMap",
			.payload.tag_byte_array.data = sc->heightmap,
			.payload.tag_byte_array.length = CHUNK_SIZE * CHUNK_SIZE,
		},
		{
			.type = TAG_LIST,
			.name = "Entities",
			.payload.tag_list = entity_sentinel ? entity_sentinel
											 : &empty_entities_sentinel,
		},
		{
			.type = TAG_LIST,
			.name = "TileEntities",
			.payload.tag_list
				= te_sentinel ? te_sentinel : &empty_tile_entities_sentinel,
		},
		{.type = TAG_BYTE,
		 .name = "CaveWiiTileEntitiesComplete",
		 /* A NULL snapshot is used by raw/test/tool writers and cannot prove that
		  * the flat compatibility tables were gathered. Emit 0, never authority. */
		 .payload.tag_byte = te && te->legacy_flat_complete ? 1 : 0},
		{.type = TAG_LONG, .name = "LastUpdate", .payload.tag_long = last_update},
		{.type = TAG_INT, .name = "xPos", .payload.tag_int = x},
		{.type = TAG_INT, .name = "zPos", .payload.tag_int = z},
		{.type = TAG_BYTE,
		 .name = "TerrainPopulated",
		 // Persist the REAL populate state: a chunk that has only received
		 // neighbour decoration spill (its own populate() not yet run) saves as
		 // 0 so it is re-decorated on reload, not silently left under-decorated.
		 .payload.tag_byte = sc->populated ? 1 : 0},
	};

	struct nbt_list
		level_list[sizeof(level_list_nodes) / sizeof(*level_list_nodes)];

	for(size_t k = 0; k < sizeof(level_list) / sizeof(*level_list); k++) {
		level_list[k].data = level_list_nodes + k;
		list_add_tail(&level_list[k].entry, &level_list_sentinel.entry);
	}

	/* THE CANONICAL SHORT-CIRCUIT (round 4). The stored record is flagged
	 * canonical (see the CANONICAL RECORD FLAG block above) and the record this
	 * call is about to write would carry the same CaveWiiTileEntitiesComplete
	 * byte, so the preservation merge is provably a no-op: it would rebuild,
	 * tag for tag, exactly the bytes the fresh `root` dump below produces. Skip
	 * the read-back entirely -- no SD read, no inflate, no parse.
	 *
	 * The one behaviour that is NOT reproduced is the whole-record no-op
	 * SUPPRESSION further down (`skip_unchanged`), which needs the stored bytes
	 * to compare against. A save that would have been suppressed is instead
	 * written, producing an IDENTICAL record at a possibly different sector --
	 * the same thing every copy-on-write rewrite already does. Measured on the
	 * far_walk PC harness before taking it: see docs/deviations.md, "Bit 31 of
	 * the per-chunk TIMESTAMP entry carries a CANONICAL-RECORD flag".
	 *
	 * `entities` is required NON-NULL as well. The flag only promises the
	 * stored Entities list is empty; with a NULL snapshot the merge takes its
	 * preserving branch instead of regenerating, and the byte-identity
	 * argument above is only proved for the regenerating one. Every
	 * server_world save that can reach the flag passes both snapshots (both
	 * are gated on the same `have_local`), so this costs nothing and removes
	 * the one path the equivalence test does not cover. */
	bool cw_complete = te && te->legacy_flat_complete && entities;
	size_t canon_index = (size_t)((x & (REGION_SIZE - 1))
								  + (z & (REGION_SIZE - 1)) * REGION_SIZE);
	/* Every existing scope, including native canonical chunks, is authoritative. */
	nbt_node* original = NULL;
	/* Disk preflight borrows this decode lease; memo hits borrow rb instead.
	 * Both sources outlive original and every scope/unchanged check. */
	struct buffer original_image = BUFFER_INIT;
	struct buffer readback_framed = BUFFER_INIT;
	uint32_t readback_value = 0;
	bool exists = false;
	bool ready = region_archive_contains(ra,x,z,&exists);
	if(!ready)
		failure_stage = "contains";
	bool canon_skip = ready && exists && cw_complete
		&& region_canon_trusted(ra) && region_canon_latest(ra, canon_index);
#ifdef CW_ROUND4_READBACK_CONTROL
	/* MEASUREMENT CONTROL ONLY -- a READ-BACK control, not a round-3 control
	 * (round-4 fix round, item 6; the old name CW_ROUND4_NO_CANON_SKIP claimed
	 * more than it did). What it changes is EXACTLY one decision: whether a
	 * trusted canonical flag is allowed to skip the pre-save read-back. What it
	 * does NOT change is anything the two arms write: the flag is still stamped
	 * into bit 31 and the journal still covers the same sectors, so both
	 * binaries produce byte-identical regions
	 * and the counter delta isolates the read-back and nothing else. That is
	 * the point -- a control that also changed the on-disk format would confound
	 * the read-back saving with a publication-cost difference. No shipping
	 * build, and no test, ever defines it. */
	canon_skip = false;
#endif
	bool read_back = ready && exists && !canon_skip;
	if(canon_skip)
		journal_stat(RJ_CANON_SKIPS, 1);
	if(read_back)
		journal_stat(RJ_READ_BACKS, 1);
	/* The read-back is charged to REGION_READ/REGION_PARSE by
	 * region_archive_read_chunk_nbt itself; everything BELOW it, up to the
	 * no-op compare, is the REGION_PRESERVE window (round 3). Kept strictly
	 * disjoint from READ/PARSE and from COMPRESS so the seven slots stay
	 * additive. */
	/* A checkpoint save (cache) always keeps its record bytes; an ordinary
	 * save of the world keeps them only for the ONE entry the memo already
	 * watches, so its next read-back stays exact without per-save copies. */
	bool memo_ok = memo && !out_record
		&& (cache || (*memo && region_readback_watching(*memo, ra, canon_index)));
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	if(s_test_encode_reference) memo_ok = false; /* frozen old arm */
#endif
	if(read_back && memo_ok && *memo)
		original = region_readback_memo(*memo, ra, x, z, canon_index);
	if(read_back && !original) {
		original = region_archive_read_chunk_nbt_ex(
			ra, x, z, true, &original_image,
			s_undo_before_write ? &readback_framed : NULL,
			&readback_value);
	}
	/* region_record_is_zero is sector I/O (an fseek/fread of the chunk's own
	 * record range), not CPU merge/preserve work, so it is resolved BEFORE the
	 * PRESERVE window opens (round-3 fix round, item 4) -- otherwise the slot
	 * would be timing a disk read it has nothing to do with. It is only ever
	 * reached when read_back is true and the read-back itself came back NULL
	 * (an existing-but-unparseable record), so it costs nothing on the far
	 * more common read_back-with-a-parsed-`original` path. */
	enum region_archive_result readback_result = ra->result;
	bool zero_record = (read_back && !original) ? region_record_is_zero(ra,x,z)
												  : false;
	tps_note(region_tps_observe, TPS_ENTER, TPS_REGION_PRESERVE);
	ptime_t preserve_start = region_work_start();
	enum item_nbt_scope_result scope = ITEM_NBT_SCOPE_OK;
	if(read_back) {
		scope = original ? (region_recovery_fault(5) ? ITEM_NBT_SCOPE_OOM
			: item_nbt_scope_check(original)) : ITEM_NBT_SCOPE_OK;
		/* Restore the existing all-zero reserved-record exception, including
		 * standalone worlds without a local entity snapshot. No NBT is lost. */
		ready = original ? scope == ITEM_NBT_SCOPE_OK : zero_record;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
		if(original && s_test_encode_reference) {
			const unsigned char* image; size_t length;
			if(item_nbt_scope_image(original, &image, &length)) {
				nbt_node* exact = item_nbt_clone_lossless(original);
				struct buffer bytes = nbt_dump_binary(exact);
				ready = bytes.data && bytes.len == length && !memcmp(bytes.data, image, length);
				nbt_free(exact); buffer_free(&bytes);
			}
		}
#endif
		if(!ready && !failure_stage)
			failure_stage = original ? "preserve_scope" : "readback_parse";
	}
	bool preserve = original != NULL;
	if(preserve) journal_stat(RJ_PRESERVE_CALLS, 1);
	bool native = original && nbt_find_by_path(original,".Level.CaveWiiTileEntitiesComplete");
	nbt_node* merged = ready && preserve && original ? nbt_clone(original) : NULL;
	bool old_lu_known = false; /* save-enc-1030: the stored LastUpdate */
	int64_t old_lu = 0;
	if(preserve && original && !merged) {
		ready = false;
		if(!failure_stage)
			failure_stage = "preserve_clone";
	}
	if(ready && merged) {
		nbt_node* old_level=nbt_find_by_path(merged,".Level");
		if(!old_level || old_level->type!=TAG_COMPOUND) {
			ready = false;
			if(!failure_stage)
				failure_stage = "preserve_level";
		}
		if(ready) {
			const nbt_node* lu = item_nbt_child(old_level, "LastUpdate");
			old_lu_known = lu && lu->type == TAG_LONG;
			old_lu = old_lu_known ? lu->payload.tag_long : 0;
		}
		for(size_t k=0;ready && k<sizeof(level_list_nodes)/sizeof(*level_list_nodes);k++) {
			nbt_node* n=&level_list_nodes[k];
			/* save-enc-1030: with a known world time the stamp is rewritten
			 * like every other Beta field (a record missing it gains it);
			 * without one the stored value is kept, as before. */
			if((!stamp_time && !strcmp(n->name,"LastUpdate"))
			   || !strcmp(n->name,"CaveWiiTileEntitiesComplete")) continue;
			nbt_node* replacement;
			if(!strcmp(n->name,"TileEntities"))
				replacement=tile_entities_preserve(item_nbt_child(old_level,n->name),n,te,native,x,z,sc->ids);
			else if(!strcmp(n->name,"Entities"))
				replacement=chunk_entities_preserve(item_nbt_child(old_level,n->name),n,entities,native,x,z);
			else replacement=nbt_clone(n);
			if(!replacement && !failure_stage)
				failure_stage = !strcmp(n->name, "TileEntities")
					? "tile_entity_preserve"
					: !strcmp(n->name, "Entities")
						? "entity_preserve" : "field_clone";
			ready=item_nbt_replace(old_level,n->name,replacement);
			if(!ready && !failure_stage)
				failure_stage = "preserve_replace";
		}
	}
	/* T4 maintainer ruling: a proven preservation/content refusal may lose
	 * stored-only tags/owners from active play ONLY after raw quarantine.
	 * Healthy records keep the lossless merge. Complete fresh snapshots must
	 * independently decode; COUNT_MISMATCH never excuses a missing row. */
	bool recoverable = !ready && failure_stage && (
		(!strcmp(failure_stage, "readback_parse") && readback_result == REGION_RESULT_CORRUPT)
		|| (!strcmp(failure_stage, "preserve_scope") && scope == ITEM_NBT_SCOPE_MISMATCH));
	if(!ready && failure_stage && !strcmp(failure_stage, "entity_preserve")) {
		enum chunk_entities_preserve_fail why = chunk_entities_preserve_last_fail();
		recoverable = why == CEP_NATIVE_UNSAFE || why == CEP_DUP_OWNER
			|| why == CEP_IMPORTED_UNMATCHED || why == CEP_PINNED_MISMATCH;
		/* The builder emits one row per snapshot entity. COUNT_MISMATCH is
		 * an unresolved invariant violation and remains refusal, never
		 * fallback. */
	}
	bool fresh_recovery = false;
	if(recoverable && cw_complete && chunk_entities_fresh_valid(
		&level_list_nodes[5], entities, x, z)
	   && region_archive_quarantine(ra, x, z, failure_stage)) {
		nbt_free(merged); merged = NULL;
		nbt_free(original); original = NULL;
		buffer_free(&original_image);
		preserve = false;
		fresh_recovery = true;
		ready = true;
		failure_stage = NULL;
		if(memo && *memo) region_readback_disarm(*memo);
		fprintf(stderr, "[chunk_recovery] fresh-save chunk=(%d,%d); stored-only owners/tags kept in quarantine\n", (int)x, (int)z);
	}
	/* THE SHORT-PATH PREDICATE (round 3): item_nbt_has_retained(merged) == false,
	 * i.e. the merged tree holds no TAG_RAW_COMPOUND node and no compound
	 * carrying nbt_parse's retained item image -- nothing foreign to preserve.
	 * Those are exactly the nodes item_nbt_clone_lossless() rewrites, so with
	 * none present the clone is a plain nbt_clone and `merged` already
	 * serialises to the identical bytes. Skipping it is byte-for-byte
	 * equivalent, not an approximation; the walk that decides it chases
	 * pointers, where the clone it replaces copies the ~80 KB of Blocks /
	 * Data / SkyLight / BlockLight / HeightMap payload. */
	if(ready && merged) {
		/* Unknown owners/subtrees can also contain retained item compounds. */
		if(item_nbt_has_retained(merged)) {
			nbt_node* exact = item_nbt_clone_lossless(merged);
			nbt_free(merged);
			merged = exact;
			if(!merged) {
				ready = false;
				if(!failure_stage)
					failure_stage = "preserve_lossless";
			}
		} else {
			journal_stat(RJ_PRESERVE_SHORT, 1);
		}
	}
	/* The whole-record no-op compare, WITHOUT the third deep clone.
	 * item_nbt_equal(item_nbt_clone_lossless(original), merged) dumped both
	 * sides to binary and memcmp'd them. But `ready` can only still be true
	 * here with a non-NULL `original` if item_nbt_scope_writable(original)
	 * returned true above, and that function's entire job is to prove
	 * nbt_dump_binary(item_nbt_clone_lossless(original)) == the retained parse
	 * image. So the left-hand side is already on the heap, byte for byte:
	 * compare the candidate's dump against the image. Same predicate, same
	 * bytes, one fewer deep clone and one fewer full dump per save.
	 * The clone path is kept for a CONSTRUCTED original (no retained image),
	 * where the certificate does not exist. */
	bool compare_ok = true;
	bool unchanged = false;
	struct buffer candidate = BUFFER_INIT;
	if(ready && merged) {
		const unsigned char* image = NULL;
		size_t image_len = 0;
		if(item_nbt_scope_image(original, &image, &image_len)) {
			candidate = nbt_dump_binary_pooled(merged, REGION_CHUNK_NBT_SIZE_HINT);
#ifdef CAVEWII_REGION_ARCHIVE_TEST
			if(s_test_encode_reference) {
				buffer_free(&candidate);
				candidate = nbt_dump_binary(merged);
			}
#endif
			compare_ok = candidate.data != NULL;
			unchanged = candidate.data && candidate.len == image_len
				&& !memcmp(candidate.data, image, candidate.len);
			/* save-enc-1030: a record that differs from the stored one ONLY in
			 * the fresh LastUpdate stamp is a no-op save. Put the stored stamp
			 * back (bytes and tree) so the record is the stored one, exactly
			 * as before this stamp existed: Beta does not save a chunk whose
			 * content did not change (Chunk.needsSaving), so its LastUpdate
			 * stays the time of the last real write. */
			size_t lu_at;
			if(!unchanged && stamp_time && old_lu_known && candidate.data
			   && candidate.len == image_len
			   && region_lu_equal_except(candidate.data, image,
					candidate.len, &lu_at)) {
				memcpy(candidate.data + lu_at, image + lu_at, 8);
				region_lu_set(merged, old_lu);
				unchanged = true;
			}
		} else {
			nbt_node* exact_original = item_nbt_clone_lossless(original);
			compare_ok = exact_original != NULL;
			unchanged = compare_ok && item_nbt_equal(exact_original, merged);
			/* save-enc-1030: the same stamp-only no-op rule as above. */
			if(!unchanged && compare_ok && stamp_time && old_lu_known) {
				region_lu_set(merged, old_lu);
				unchanged = item_nbt_equal(exact_original, merged);
				if(!unchanged)
					region_lu_set(merged, last_update);
			}
			nbt_free(exact_original);
		}
	}
	if(original && !compare_ok) {
		ready = false;
		unchanged = false;
		if(!failure_stage)
			failure_stage = "preserve_compare";
	}
	/* The compare is the last reader of the borrowed original image.
	 * Return its decode lease before dump/output compression needs slots. */
	nbt_free(original); original = NULL;
	buffer_free(&original_image);
	region_work_end(6, preserve_start);
	tps_note(region_tps_observe, TPS_LEAVE, TPS_REGION_PRESERVE);
	tps_save_callback census = __atomic_load_n(&region_tps_save, __ATOMIC_ACQUIRE);
	/* The census measures the legacy write path, including redundant writes and
	 * injected commit failures. Outside an active census, preserve the lossless
	 * import path's semantic no-op suppression. */
	/* S2: a caller that RETAINS the record needs real bytes to retry from;
	 * the unchanged short-circuit compares against an in-memory offset that
	 * may name an UNPUBLISHED delta of this very batch. */
	bool skip_unchanged = unchanged && !census && !out_record;
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	/* Frozen old arm: discard the compare dump and serialize the tree AGAIN
	 * through the original nbt_dump_compressed_hint path below. */
	if(s_test_encode_reference) buffer_free(&candidate);
#endif
	tps_note(region_tps_observe, TPS_ENTER, TPS_REGION_COMPRESS);
	ptime_t compress_start = region_work_start();
	struct buffer kept = BUFFER_INIT;
	struct buffer res = ready && !skip_unchanged
		? (cache ? region_checkpoint_encode(merged ? merged : &root,
			candidate.data ? &candidate : NULL, cache, &kept)
			: candidate.data ? region_payload_compress(candidate)
			: memo_ok ? region_payload_dump_keep(merged ? merged : &root, &kept)
			: region_payload_dump(merged ? merged : &root))
		: BUFFER_INIT;
	/* The exact uncompressed record bytes, kept to arm the read-back memo. */
	struct buffer memo_src = memo_ok
		? (candidate.data ? candidate : kept) : BUFFER_INIT;
	if(!memo_src.data) { buffer_free(&candidate); buffer_free(&kept); }
	region_work_end(3, compress_start);
	tps_note(region_tps_observe, TPS_LEAVE, TPS_REGION_COMPRESS);
	struct tps_save_input input = {.bytes = res.data, .length = res.len,
		.previous = sc->census_save_hash};
	if(census && res.data) {
		census(TPS_SAVE_COMPARE_BEGIN, &input);
		if(input.active && input.candidate) region_census_compare(ra, x, z, &input);
		census(TPS_SAVE_COMPARE_END, &input);
	}
	/* A record is CANONICAL when it is the plain fresh-root dump (nothing was
	 * merged in), it carries no tile entities and no entities, and its
	 * CaveWiiTileEntitiesComplete byte is 1 -- the exact preconditions the
	 * short-circuit above relies on. Decided here, while `merged` and the two
	 * build sentinels are still live; commit_buffer consumes and clears it. */
	bool canonical_record
		= !merged && !te_sentinel && !entity_sentinel && cw_complete;
	nbt_free(merged);
	tile_entities_build_free(te_arena);
	chunk_entities_build_free(entity_arena);
	tps_note(region_tps_observe, TPS_ENTER, TPS_REGION_COMMIT);
	ptime_t commit_start = region_work_start();
	ra->next_write_canonical = canonical_record;
	/* SAVE-ON-CARVE-EMPTY: a record the caller RETAINS outlives this save, so
	 * it leaves the save reserve first (an exact strict-MEM2 copy, the same
	 * allocation buffer_clone_exact made before). Refused = this save fails
	 * before anything is written, exactly as a refused record copy did. */
	if(out_record && res.data && buffer_unreserve(&res)) {
		fprintf(stderr, "[region_save] chunk=(%d,%d) retained record copy "
						"refused (%zu bytes)\n", (int)x, (int)z, res.len);
		buffer_free(&res);
	}
	/* G9 R19: a non-retaining save hands its record bytes to the deferred
	 * write op instead of copying them (consume-once; ignored when off).
	 * Reserve bytes are never handed over: in deferred-I/O mode the op then
	 * takes its existing non-stolen path and copies the record to a MEM1
	 * malloc, where before this save's carve buffer was handed over. */
	s_rio_steal_next = out_record || nbt_save_reserve_owns(res.data) ? NULL : &res;
	if(readback_framed.data) {
		s_undo_framed.ra = ra;
		s_undo_framed.x = x;
		s_undo_framed.z = z;
		s_undo_framed.value = readback_value;
		s_undo_framed.buf = &readback_framed;
	}
	bool success = ready && (skip_unchanged || (res.data && region_archive_commit_buffer(ra,x,z,&res)));
	s_undo_framed.ra = NULL;
	s_undo_framed.buf = NULL;
	buffer_free(&readback_framed);
	s_rio_steal_next = NULL;
	ra->next_write_canonical = false;
	/* A recovery notice claims a real save. Settle this rare replacement via
	 * the SAME journal/retry machinery before reporting recovery success. */
	if(success && fresh_recovery) success = region_archive_sync(ra);
	ra->last_save_recovered = success && fresh_recovery;
	if(!success) {
		if(!failure_stage)
			failure_stage = !ready ? "preserve"
				: !skip_unchanged && !res.data ? "compress" : "commit";
		fprintf(stderr,
				"[region_save] result=fail chunk=(%d,%d) stage=%s\n",
				(int)x, (int)z, failure_stage);
		region_save_failure_note(failure_stage); /* H1: heartbeat-visible */
	} else if(skip_unchanged)
		__atomic_fetch_add(&s_save_skip_unchanged, 1u, __ATOMIC_RELAXED);
	if(memo_src.data) {
		/* skip_unchanged: the stored record is the retained image, which the
		 * compare above proved equal to `candidate`. A commit: the stored
		 * record is compress(memo_src). Either way inflate(stored)==memo_src. */
		if(success && *memo)
			region_readback_arm(*memo, ra, canon_index, &memo_src);
		else if(*memo) region_readback_disarm(*memo);
		buffer_free(&candidate); buffer_free(&kept);
	}
	region_work_end(4, commit_start);
	tps_note(region_tps_observe, TPS_LEAVE, TPS_REGION_COMMIT);
	if(census && input.active) {
		input.success = success;
		census(TPS_SAVE_RESULT, &input);
	}
	/* S2 (two-phase retirement): hand the committed record to a caller that
	 * must keep a retry source after it frees the live chunk. An unchanged
	 * record (skip_unchanged) hands back an EMPTY buffer: nothing was
	 * appended, the epoch did not move, and there is nothing to retry. */
	if(success && out_record) {
		*out_record = res;
		res = BUFFER_INIT;
	}
	buffer_free(&res);
	return success;
}

bool region_archive_set_chunk(struct region_archive* ra, w_coord_t x,
							  w_coord_t z, struct server_chunk* sc,
							  const struct chunk_tile_entities* te,
							  const struct chunk_entities* entities) {
	return region_archive_set_chunk_impl(ra, x, z, sc, te, entities, NULL, NULL, NULL);
}

bool region_archive_set_chunk_cached(struct region_archive* ra, w_coord_t x,
	w_coord_t z, struct server_chunk* sc, const struct chunk_tile_entities* te,
	const struct chunk_entities* entities, struct region_encode_cache** cache) {
	assert(cache);
	return region_archive_set_chunk_impl(ra, x, z, sc, te, entities, NULL, cache, cache);
}

bool region_archive_set_chunk_watched(struct region_archive* ra, w_coord_t x,
	w_coord_t z, struct server_chunk* sc, const struct chunk_tile_entities* te,
	const struct chunk_entities* entities, struct region_encode_cache** memo) {
	assert(memo);
	return region_archive_set_chunk_impl(ra, x, z, sc, te, entities, NULL, NULL, memo);
}

bool region_archive_set_chunk_retain(struct region_archive* ra, w_coord_t x,
									 w_coord_t z, struct server_chunk* sc,
									 const struct chunk_tile_entities* te,
									 const struct chunk_entities* entities,
									 struct buffer* out_record) {
	assert(out_record);
	*out_record = BUFFER_INIT;
	return region_archive_set_chunk_impl(ra, x, z, sc, te, entities,
											 out_record, NULL, NULL);
}

bool region_archive_copy_pending_record(struct region_archive* ra, w_coord_t x,
    w_coord_t z, uint64_t job, struct buffer* out_record) {
	assert(ra && out_record);
	region_archive_assert_owner(ra);
	*out_record = BUFFER_INIT;
	bool exists = false;
	/* Verify the expected job after obtaining the readable index. A settled
	 * rollback can name OLD bytes, which must never become NEW's retry copy. */
	if(!region_archive_contains(ra, x, z, &exists) || !exists
	   || region_archive_save_state(ra, job) != REGION_SAVE_PENDING
	   || region_archive_chunk_job(ra, x, z) != job)
		return false;
	uint32_t value = ra->offsets[(x & (REGION_SIZE - 1))
		+ (z & (REGION_SIZE - 1)) * REGION_SIZE];
	const struct region_io_op* queued = s_rio_enabled
		? rio_find_write(ra, value) : NULL;
	if(queued) {
		unsigned char* bytes = malloc(queued->data.len);
		if(!bytes) return false;
		memcpy(bytes, queued->data.data, queued->data.len);
		*out_record = (struct buffer){bytes, queued->data.len, queued->data.len, 0};
		return true;
	}
	uint8_t* bytes = NULL;
	uint32_t length = 0;
	uint8_t type = 0;
	FILE* file = rio_record_file(ra, value >> 8,
		(size_t)(value & 255) * REGION_SECTOR_SIZE);
	bool ok = file && region_read_record(file, value >> 8, value & 255,
		&bytes, &length, &type, NULL);
	if(!rio_record_file_close(ra, file)) ok = false;
	/* Pending CaveWii records are zlib; recommit_record supplies that framing. */
	if(!ok || type != 2) { free(bytes); return false; }
	memmove(bytes, bytes + 5, length - 1);
	*out_record = (struct buffer){bytes, length - 1,
		(size_t)(value & 255) * REGION_SECTOR_SIZE, 0};
	return true;
}

bool region_archive_recommit_record(struct region_archive* ra, w_coord_t x,
									w_coord_t z, const struct buffer* record) {
	assert(ra && record);
	region_archive_assert_owner(ra);
	assert(CHUNK_REGION_COORD(x) == ra->x && CHUNK_REGION_COORD(z) == ra->z);
	(void)region_io_wait(ra, false);
	rio_reconcile(ra);
	if(!ra->file || !record->data || !record->len)
		return false;
	/* Astra review 2026-09-10: with no batch open this append would publish
	 * itself at once, and region_publish_pending_at refuses that while the
	 * previous failure is unsurfaced (`publish_blocked`). Refuse BEFORE the
	 * append, so a blocked reload writes nothing (the old shape appended the
	 * delta, then failed the publish, and the next seam appended the same
	 * bytes again). An open batch still admits the retry: it joins the batch
	 * and the batch-end seam reports the latch first. */
	if(ra->publish_blocked && !ra->batch_open)
		return false;
	/* The retry re-appends the SAME compressed bytes the failed batch carried;
	 * the canonical-record flag is deliberately left clear (conservative: the
	 * next save of this slot does a read-back merge instead of trusting the
	 * flag), exactly like every other raw commit. */
	ra->next_write_canonical = false;
	return region_archive_commit_buffer(ra, x, z, record);
}

bool region_archive_read_stored(struct region_archive* ra, w_coord_t x,
	w_coord_t z, enum region_stored_kind* kind, struct buffer* out_record) {
	assert(ra && kind && out_record);
	region_archive_assert_owner(ra);
	*out_record = BUFFER_INIT;
	*kind = REGION_STORED_ABSENT;
	bool exists = false;
	/* contains() waits for the helper to leave the handle and answers from
	 * the index; a coordinate outside this region is a caller error. */
	if(!ra->file || !region_archive_contains(ra, x, z, &exists))
		return false;
	if(!exists)
		return true;
	uint32_t value = ra->offsets[(x & (REGION_SIZE - 1))
		+ (z & (REGION_SIZE - 1)) * REGION_SIZE];
	if(s_undo_framed.ra == ra && s_undo_framed.x == x && s_undo_framed.z == z
	   && s_undo_framed.value == value && s_undo_framed.buf
	   && s_undo_framed.buf->data && s_undo_framed.buf->len >= 6) {
		*out_record = *s_undo_framed.buf;
		*s_undo_framed.buf = BUFFER_INIT;
		s_undo_framed.ra = NULL;
		s_undo_framed.buf = NULL;
		*kind = REGION_STORED_RAW;
		return true;
	}
	if(s_rio_enabled) {
		const struct region_io_op* queued = rio_find_write(ra, value);
		if(queued) {
			size_t framed = queued->data.len + 5;
			uint8_t* bytes = malloc(framed);
			if(!bytes)
				return false;
			uint32_t length = (uint32_t)(queued->data.len + 1);
			bytes[0] = (uint8_t)(length >> 24);
			bytes[1] = (uint8_t)(length >> 16);
			bytes[2] = (uint8_t)(length >> 8);
			bytes[3] = (uint8_t)length;
			bytes[4] = 2; /* deferred IO writes type 2 (zlib) */
			memcpy(bytes + 5, queued->data.data, queued->data.len);
			*out_record = (struct buffer){bytes, framed, framed, 0};
			*kind = REGION_STORED_RAW;
			return true;
		}
	}
	uint8_t* bytes = NULL;
	uint32_t length = 0;
	uint8_t type = 0;
	enum region_archive_result result = REGION_RESULT_TRANSIENT;
	bool ok = false;
	if(s_rio_enabled) {
		FILE* file = rio_record_file(ra, value >> 8,
			(size_t)(value & 255) * REGION_SECTOR_SIZE);
		ok = file && region_read_record(file, value >> 8, value & 255,
			&bytes, &length, &type, &result);
		if(!rio_record_file_close(ra, file))
			ok = false;
	} else {
		ok = region_read_record(ra->file, value >> 8, value & 255, &bytes,
			&length, &type, &result);
		clearerr(ra->file);
	}
	if(!ok) {
		free(bytes);
		if(result != REGION_RESULT_CORRUPT)
			return false;
		*kind = REGION_STORED_OPAQUE;
		return true;
	}
	if(length < 2) {
		free(bytes);
		*kind = REGION_STORED_OPAQUE;
		return true;
	}
	/* The framed record as stored: 4-byte length, the type byte, the payload
	 * (length counts the type byte). Every type goes back as it was. */
	(void)type;
	*out_record = (struct buffer){bytes, (size_t)length + 4,
		(size_t)(value & 255) * REGION_SECTOR_SIZE, 0};
	*kind = REGION_STORED_RAW;
	return true;
}

bool region_archive_restore_stored(struct region_archive* ra, w_coord_t x,
	w_coord_t z, const uint8_t* framed, size_t len) {
	assert(ra && framed);
	region_archive_assert_owner(ra);
	assert(CHUNK_REGION_COORD(x) == ra->x && CHUNK_REGION_COORD(z) == ra->z);
	(void)region_io_wait(ra, false);
	rio_reconcile(ra);
	if(len < 6 || !ra->file || (ra->publish_blocked && !ra->batch_open))
		return false;
	struct buffer payload = {(unsigned char*)framed + 5, len - 5, len - 5, 0};
	if(s_rio_enabled && framed[4] == 2)
		return region_archive_recommit_record(ra, x, z, &payload);
	if(s_rio_enabled) {
		/* Deferred IO frames type 2 (zlib) only; drain the worker on this
		 * handle and commit non-type-2 records (e.g. legacy Beta type-1 gzip)
		 * via the synchronous path, then resync deferred byte tracking. */
		rio_wait_handle(ra);
		rio_reconcile(ra);
		if(!ra->file || ra->rio_dead_seen
		   || (ra->publish_blocked && !ra->batch_open))
			return false;
		rio_shadow_prune(ra, true);
	}
	ra->next_write_canonical = false;
	s_overwrite_type = framed[4];
	bool ok = region_archive_commit_buffer(ra, x, z, &payload);
	s_overwrite_type = 2;
	if(s_rio_enabled && ra->file) {
		uint32_t file_sectors;
		unsigned long file_bytes;
		clearerr(ra->file);
		if(region_file_sector_count(ra->file, &file_sectors, &file_bytes)) {
			if(file_bytes > ra->rio_file_bytes)
				ra->rio_file_bytes = file_bytes;
			if(file_bytes > ra->rio_disk_bytes)
				ra->rio_disk_bytes = file_bytes;
			if(ok && !ra->batch_open)
				__atomic_store_n(&ra->rio_read_bytes, ra->rio_disk_bytes,
								 __ATOMIC_RELEASE);
		}
		rio_rebuild(ra);
	}
	return ok;
}

bool region_archive_remove_chunk(struct region_archive* ra, w_coord_t x,
	w_coord_t z) {
	assert(ra);
	region_archive_assert_owner(ra);
	assert(CHUNK_REGION_COORD(x) == ra->x && CHUNK_REGION_COORD(z) == ra->z);
	(void)region_io_wait(ra, false);
	rio_reconcile(ra);
	if(!ra->file || (ra->publish_blocked && !ra->batch_open))
		return false;
	/* Same order as region_archive_commit_buffer: a full batch publishes
	 * before this delta joins it. */
	if(ra->pending_count >= REGION_BATCH_MAX
	   && !(s_rio_enabled ? rio_publish(ra, RP_OVERFLOW, false, false)
						  : region_publish_pending_at(ra, RP_OVERFLOW, false)))
		return false;
	FILE* f = ra->file;
	if(!f)
		return false;
	size_t index = (size_t)((x & (REGION_SIZE - 1))
		+ (z & (REGION_SIZE - 1)) * REGION_SIZE);
	uint32_t old_data = ra->offsets[index];
	if(old_data == 0)
		return true; /* already absent */
	ra->next_write_canonical = false;
	bool joined = false;
	for(size_t k = 0; k < ra->pending_count; k++)
		if(ra->pending_index[k] == (uint16_t)index) {
			joined = true;
			ra->pending_canon[k] = false;
			break;
		}
	if(!joined && ra->pending_count >= REGION_BATCH_MAX)
		return false;
	if(!joined) {
		/* The on-disk index still names old_data: it is the journal's
		 * before-image contribution and stays reserved until publication. */
		ra->pending_index[ra->pending_count] = (uint16_t)index;
		ra->pending_old[ra->pending_count] = old_data;
		ra->pending_canon[ra->pending_count] = false;
		ra->pending_count++;
		if(!ra->cur_job)
			ra->cur_job = s_job_next++;
	}
	ra->last_join_job = ra->cur_job;
	region_offset_store(ra, index, 0);
	if(s_rio_enabled) {
		rio_rebuild(ra);
		if(!ra->batch_open && !rio_publish(ra, RP_IMMEDIATE, false, true))
			return false;
		return true;
	}
	uint32_t file_sectors;
	unsigned long file_bytes;
	bool ok = region_file_sector_count(f, &file_sectors, &file_bytes)
		&& rebuild_occupied_list(ra, file_sectors, file_bytes, false);
	if(!ok) {
		if(!joined)
			ra->pending_count--;
		region_offset_store(ra, index, old_data);
		clearerr(f);
		if(region_file_sector_count(f, &file_sectors, &file_bytes))
			rebuild_occupied_list(ra, file_sectors, file_bytes, false);
		return false;
	}
	if(!ra->batch_open && !region_publish_pending_at(ra, RP_IMMEDIATE, false))
		return false;
	return true;
}

#define REGION_COLUMN_BLOCKS (CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT)
#define WALL_SIGN_METADATA_VERSION 2
#define WALL_SIGN_METADATA_MARKER ".Level.CaveWiiWallSignMetadataVersion"

static uint8_t region_metadata_get(const uint8_t* data, size_t index) {
	return (data[index / 2] >> ((index & 1) * 4)) & 0x0F;
}

static void region_metadata_set(uint8_t* data, size_t index, uint8_t value) {
	unsigned shift = (unsigned)(index & 1) * 4;
	data[index / 2] = (uint8_t)((data[index / 2] & ~(0x0FU << shift))
		| ((value & 0x0F) << shift));
}

static bool region_wall_sign_marker_current(nbt_node* chunk, bool* current) {
	assert(chunk && current);
	nbt_node* marker = nbt_find_by_path(chunk, WALL_SIGN_METADATA_MARKER);
	if(!marker) {
		*current = false;
		return true;
	}
	if(marker->type != TAG_BYTE || marker->payload.tag_byte < 0
	   || marker->payload.tag_byte > WALL_SIGN_METADATA_VERSION)
		return false;
	*current = marker->payload.tag_byte == WALL_SIGN_METADATA_VERSION;
	return true;
}

static bool region_wall_sign_stamp_chunk(nbt_node* chunk) {
	nbt_node* marker = nbt_find_by_path(chunk, WALL_SIGN_METADATA_MARKER);
	if(marker) {
		if(marker->type != TAG_BYTE)
			return false;
		marker->payload.tag_byte = WALL_SIGN_METADATA_VERSION;
		return true;
	}

	nbt_node* level = nbt_find_by_path(chunk, ".Level");
	if(!level || level->type != TAG_COMPOUND || !level->payload.tag_compound)
		return false;
	marker = calloc(1, sizeof(*marker));
	struct nbt_list* entry = malloc(sizeof(*entry));
	const char name[] = "CaveWiiWallSignMetadataVersion";
	char* marker_name = malloc(sizeof(name));
	if(!marker || !entry || !marker_name) {
		free(marker);
		free(entry);
		free(marker_name);
		return false;
	}
	memcpy(marker_name, name, sizeof(name));
	marker->type = TAG_BYTE;
	marker->name = marker_name;
	marker->payload.tag_byte = WALL_SIGN_METADATA_VERSION;
	entry->data = marker;
	list_add_tail(&entry->entry, &level->payload.tag_compound->entry);
	return true;
}

struct wall_sign_metadata_evidence {
	bool beta;
	bool legacy;
	bool wall_sign_seen;
	bool current_marker_seen;
};

/* dropin-1029 (review round 1): a chunk that proves ITSELF Beta-written keeps
 * its wall signs as they are -- decided PER CHUNK, never world-wide. Beta's
 * wall-sign metadata is the face it was placed on, 2..5 (ItemSign.onItemUse
 * :10-41 setBlockAndMetadataWithNotify(..., signWall, var7) for the clicked
 * side; BlockSign.setBlockBoundsBasedOnState :37-51 handles exactly 2..5),
 * and Beta's ChunkLoader.storeChunkInCompound :112 stamps every saved chunk
 * with LastUpdate = World.getWorldTime() (> 0). This port writes 0 for every
 * chunk it creates and, from 08-21 to 09-08, wrote 0 on every re-save too;
 * since 09-06 it also adds CaveWii* tags. So: LastUpdate > 0, no CaveWii* tag,
 * and every wall sign in 2..5 = the chunk was last written by Beta and its
 * signs are Beta's. Such a chunk contributes no evidence and is never
 * rewritten. Every other chunk is judged by the unchanged world-level rule
 * (2/3 Beta, 6/7 legacy, 4/5 ambiguous -> refused without legacy provenance).
 * Shared by the staged inspection, the survey and the migration. */
static bool region_wall_sign_chunk_beta_proven(nbt_node* chunk,
											   const uint8_t* blocks,
											   const uint8_t* metadata) {
	nbt_node* level = nbt_find_by_path(chunk, ".Level");
	if(!level || level->type != TAG_COMPOUND || !level->payload.tag_compound)
		return false;
	bool last_update = false;
	struct list_head* cur;
	list_for_each(cur, &level->payload.tag_compound->entry) {
		nbt_node* n = list_entry(cur, struct nbt_list, entry)->data;
		if(!n || !n->name)
			continue;
		if(!strncmp(n->name, "CaveWii", 7))
			return false;
		if(!strcmp(n->name, "LastUpdate") && n->type == TAG_LONG
		   && n->payload.tag_long > 0)
			last_update = true;
	}
	if(!last_update)
		return false;
	for(size_t index = 0; index < REGION_COLUMN_BLOCKS; index++) {
		if(blocks[index] != BLOCK_SIGN)
			continue;
		uint8_t meta = region_metadata_get(metadata, index);
		if(meta < 2 || meta > 5)
			return false;
	}
	return true;
}

static bool region_wall_sign_inspect_chunk(
	struct region_archive* ra, w_coord_t x, w_coord_t z,
	struct wall_sign_metadata_evidence* evidence,
	struct wall_sign_metadata_migration_stats* stats) {
	nbt_node* chunk = region_archive_read_chunk_nbt(ra, x, z, false, NULL);
	if(!chunk)
		return false;
	stats->chunks_scanned++;

	bool marker_current = false;
	if(!region_wall_sign_marker_current(chunk, &marker_current)) {
		nbt_free(chunk);
		return false;
	}
	if(marker_current) {
		/* This marker proves only that the chunk is already converted. The
		 * durable world-level intent, never this marker, authorizes a retry. */
		evidence->current_marker_seen = true;
		nbt_free(chunk);
		return true;
	}

	nbt_node* blocks = nbt_find_by_path(chunk, ".Level.Blocks");
	nbt_node* metadata = nbt_find_by_path(chunk, ".Level.Data");
	if(!blocks || !metadata || blocks->type != TAG_BYTE_ARRAY
	   || metadata->type != TAG_BYTE_ARRAY
	   || blocks->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS
	   || metadata->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS / 2) {
		nbt_free(chunk);
		return false;
	}
	if(region_wall_sign_chunk_beta_proven(
		   chunk, (const uint8_t*)blocks->payload.tag_byte_array.data,
		   (const uint8_t*)metadata->payload.tag_byte_array.data)) {
		nbt_free(chunk);
		return true;
	}

	for(size_t index = 0; index < REGION_COLUMN_BLOCKS; index++) {
		if(blocks->payload.tag_byte_array.data[index] != BLOCK_SIGN)
			continue;
		evidence->wall_sign_seen = true;
		uint8_t meta
			= region_metadata_get(metadata->payload.tag_byte_array.data, index);
		if(meta == 2 || meta == 3)
			evidence->beta = true;
		else if(meta == 6 || meta == 7)
			evidence->legacy = true;
	}

	nbt_free(chunk);
	return true;
}

/* Legacy migrations mutate the parsed tree directly. Refuse a scope whose
 * ordinary encoding would discard imported bytes before making any edits. */
static nbt_node* region_migration_read_lossless(
	struct region_archive* ra, w_coord_t x, w_coord_t z) {
	nbt_node* chunk = region_archive_read_chunk_nbt(ra, x, z, true, NULL);
	nbt_node* exact = item_nbt_clone_lossless(chunk);
	bool safe = chunk && exact && item_nbt_scope_writable(chunk)
		&& item_nbt_equal(chunk, exact);
	nbt_free(exact);
	if(!safe) {
		nbt_free(chunk);
		return NULL;
	}
	return chunk;
}

static bool region_wall_sign_migrate_chunk(
	struct region_archive* ra, w_coord_t x, w_coord_t z,
	struct wall_sign_metadata_migration_stats* stats) {
	nbt_node* chunk = region_migration_read_lossless(ra, x, z);
	if(!chunk)
		return false;

	bool marker_current = false;
	if(!region_wall_sign_marker_current(chunk, &marker_current)) {
		nbt_free(chunk);
		return false;
	}
	if(marker_current) {
		nbt_free(chunk);
		return true;
	}

	nbt_node* blocks = nbt_find_by_path(chunk, ".Level.Blocks");
	nbt_node* metadata = nbt_find_by_path(chunk, ".Level.Data");
	if(!blocks || !metadata || blocks->type != TAG_BYTE_ARRAY
	   || metadata->type != TAG_BYTE_ARRAY
	   || blocks->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS
	   || metadata->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS / 2) {
		nbt_free(chunk);
		return false;
	}
	if(region_wall_sign_chunk_beta_proven(
		   chunk, (const uint8_t*)blocks->payload.tag_byte_array.data,
		   (const uint8_t*)metadata->payload.tag_byte_array.data)) {
		nbt_free(chunk); /* Beta's own signs: never rewritten */
		return true;
	}

	size_t rewritten = 0;
	for(size_t index = 0; index < REGION_COLUMN_BLOCKS; index++) {
		if(blocks->payload.tag_byte_array.data[index] != BLOCK_SIGN)
			continue;
		uint8_t old_meta
			= region_metadata_get(metadata->payload.tag_byte_array.data, index);
		if(old_meta >= 4 && old_meta <= 7) {
			region_metadata_set(
				metadata->payload.tag_byte_array.data, index,
				(uint8_t)(old_meta - 2));
			rewritten++;
		}
	}
	if(rewritten == 0) {
		nbt_free(chunk);
		return true;
	}

	/* The marker and rewritten nibbles enter one copy-on-write MCR record. If
	 * level.dat is still version 1 after a crash, a durable converted record is
	 * skipped on retry; an uncommitted record still exposes the untouched old
	 * payload. Ambiguous metadata 4/5 is therefore never converted twice. */
	if(!region_wall_sign_stamp_chunk(chunk)) {
		nbt_free(chunk);
		return false;
	}
	struct buffer compressed = region_payload_dump(chunk);
	bool success = compressed.data
		&& region_archive_commit_buffer(ra, x, z, &compressed);
	buffer_free(&compressed);
	nbt_free(chunk);
	if(success)
		stats->signs_rewritten += rewritten;
	return success;
}

static bool region_filename_parse(const char* name, w_coord_t* x,
								  w_coord_t* z) {
	assert(name && x && z);
	if(name[0] != 'r' || name[1] != '.')
		return false;
	char* end = NULL;
	errno = 0;
	long parsed_x = strtol(name + 2, &end, 10);
	if(errno == ERANGE || end == name + 2 || *end != '.'
	   || parsed_x < INT32_MIN || parsed_x > INT32_MAX)
		return false;
	const char* z_start = end + 1;
	errno = 0;
	long parsed_z = strtol(z_start, &end, 10);
	if(errno == ERANGE || end == z_start || strcmp(end, ".mcr") != 0
	   || parsed_z < INT32_MIN || parsed_z > INT32_MAX)
		return false;
	*x = (w_coord_t)parsed_x;
	*z = (w_coord_t)parsed_z;
	return true;
}

static bool region_chunk_coord(w_coord_t region, int local,
							   w_coord_t* chunk) {
	int64_t value = (int64_t)region * REGION_SIZE + local;
	if(value < INT32_MIN || value > INT32_MAX)
		return false;
	*chunk = (w_coord_t)value;
	return true;
}

static bool region_wall_sign_inspect_directory(
	string_t world_name, enum world_dim dimension,
	struct wall_sign_metadata_evidence* evidence,
	struct wall_sign_metadata_migration_stats* stats) {
	string_t directory;
	if(dimension == WORLD_DIM_OVERWORLD)
		string_init_printf(
			directory, "%s/region", string_get_cstr(world_name));
	else
		string_init_printf(
			directory, "%s/DIM-1/region", string_get_cstr(world_name));

	errno = 0;
	DIR* dir = opendir(string_get_cstr(directory));
	if(!dir) {
		bool absent = errno == ENOENT;
		string_clear(directory);
		return absent;
	}

	bool success = true;
	for(;;) {
		errno = 0;
		struct dirent* entry = readdir(dir);
		if(!entry) {
			if(errno != 0)
				success = false;
			break;
		}
		w_coord_t region_x, region_z;
		if(!region_filename_parse(entry->d_name, &region_x, &region_z))
			continue;

		struct region_archive archive;
		if(!region_archive_create(
			   &archive, world_name, region_x, region_z, dimension)) {
			success = false;
			break;
		}
		stats->regions_scanned++;
		bool region_ok = true;
		for(int local_z = 0; local_z < REGION_SIZE && region_ok; local_z++)
			for(int local_x = 0; local_x < REGION_SIZE; local_x++) {
				w_coord_t chunk_x, chunk_z;
				if(!region_chunk_coord(region_x, local_x, &chunk_x)
				   || !region_chunk_coord(region_z, local_z, &chunk_z)) {
					region_ok = false;
					break;
				}
				bool exists = false;
				if(!region_archive_contains(
					   &archive, chunk_x, chunk_z, &exists)) {
					region_ok = false;
					break;
				}
				if(exists && !region_wall_sign_inspect_chunk(
							  &archive, chunk_x, chunk_z, evidence, stats)) {
					region_ok = false;
					break;
				}
			}

		bool closed = region_archive_destroy(&archive);
		if(!region_ok || !closed) {
			success = false;
			break;
		}
	}
	if(closedir(dir) != 0)
		success = false;
	string_clear(directory);
	return success;
}

static bool region_wall_sign_migrate_directory(
	string_t world_name, enum world_dim dimension,
	struct wall_sign_metadata_migration_stats* stats) {
	string_t directory;
	if(dimension == WORLD_DIM_OVERWORLD)
		string_init_printf(
			directory, "%s/region", string_get_cstr(world_name));
	else
		string_init_printf(
			directory, "%s/DIM-1/region", string_get_cstr(world_name));

	errno = 0;
	DIR* dir = opendir(string_get_cstr(directory));
	if(!dir) {
		bool absent = errno == ENOENT;
		string_clear(directory);
		return absent;
	}

	bool success = true;
	for(;;) {
		errno = 0;
		struct dirent* entry = readdir(dir);
		if(!entry) {
			if(errno != 0)
				success = false;
			break;
		}
		w_coord_t region_x, region_z;
		if(!region_filename_parse(entry->d_name, &region_x, &region_z))
			continue;

		struct region_archive archive;
		if(!region_archive_create(
			   &archive, world_name, region_x, region_z, dimension)) {
			success = false;
			break;
		}
		bool region_ok = true;
		for(int local_z = 0; local_z < REGION_SIZE && region_ok; local_z++)
			for(int local_x = 0; local_x < REGION_SIZE; local_x++) {
				w_coord_t chunk_x, chunk_z;
				if(!region_chunk_coord(region_x, local_x, &chunk_x)
				   || !region_chunk_coord(region_z, local_z, &chunk_z)) {
					region_ok = false;
					break;
				}
				bool exists = false;
				if(!region_archive_contains(
					   &archive, chunk_x, chunk_z, &exists)) {
					region_ok = false;
					break;
				}
				if(exists && !region_wall_sign_migrate_chunk(
							  &archive, chunk_x, chunk_z, stats)) {
					region_ok = false;
					break;
				}
			}

		/* Even a failed later chunk may follow earlier successful conversions.
		 * Make their in-record markers durable so the next attempt skips them. */
		bool synced = region_archive_sync(&archive);
		bool closed = region_archive_destroy(&archive);
		if(!region_ok || !synced || !closed) {
			success = false;
			break;
		}
	}
	if(closedir(dir) != 0)
		success = false;
	string_clear(directory);
	return success;
}

static bool region_wall_sign_resolve(
	const struct wall_sign_metadata_evidence* evidence_in,
	bool cavewii_created, bool legacy_intent,
	enum wall_sign_metadata_resolution* resolution);
bool region_archive_prepare_wall_sign_metadata(
	string_t world_name, bool cavewii_created, bool legacy_intent,
	enum wall_sign_metadata_resolution* resolution,
	struct wall_sign_metadata_migration_stats* stats) {
	assert(world_name && resolution && stats);
	/* These walk the region DIRECTORY and open each file by path with their
	 * own FILE*, outside the handle table, so the helper must be idle first. */
	region_io_drain_all();
	memset(stats, 0, sizeof(*stats));
	struct wall_sign_metadata_evidence evidence = {0};
	if(!region_wall_sign_inspect_directory(
		   world_name, WORLD_DIM_OVERWORLD, &evidence, stats)
	   || !region_wall_sign_inspect_directory(
		   world_name, WORLD_DIM_NETHER, &evidence, stats))
		return false;
	if(!region_wall_sign_resolve(&evidence, cavewii_created, legacy_intent,
								 resolution))
		return true;

	if(!region_wall_sign_migrate_directory(
		   world_name, WORLD_DIM_OVERWORLD, stats)
	   || !region_wall_sign_migrate_directory(
		   world_name, WORLD_DIM_NETHER, stats))
		return false;
	*resolution = WALL_SIGN_METADATA_MIGRATED;
	return true;
}

/* The world-level decision over a COMPLETE two-dimension evidence scan.
 * Returns false with *resolution set when no conversion runs; true when the
 * durable legacy intent authorizes the conversion pass. Shared by the staged
 * pass above and the IMP-MIGRATE-FAST survey path, so both decide from the
 * same evidence with the same rule. */
static bool region_wall_sign_resolve(
	const struct wall_sign_metadata_evidence* evidence_in,
	bool cavewii_created, bool legacy_intent,
	enum wall_sign_metadata_resolution* resolution) {
	struct wall_sign_metadata_evidence evidence = *evidence_in;
	/* An unmarked 2/3 cannot come from the old CaveWii encoding. Combined
	 * with any positive legacy provenance it proves a mixed/unsafe world. */
	if(evidence.beta
	   && (evidence.legacy || cavewii_created || legacy_intent)) {
		*resolution = WALL_SIGN_METADATA_REFUSED_MIXED;
		return false;
	}
	if(evidence.beta) {
		*resolution = WALL_SIGN_METADATA_ALREADY_BETA;
		return false;
	}
	/* A complete two-dimension scan that found no wall-sign block has no
	 * metadata to reinterpret. This is a real no-op schema step, so a tagless
	 * world may be stamped version 2 without manufacturing provenance or
	 * touching any region byte. A current per-chunk marker is deliberately not
	 * accepted as "empty": that early-returned chunk was not inspected, and its
	 * marker alone does not authorize a world-level upgrade. */
	if(!legacy_intent && !evidence.wall_sign_seen
	   && !evidence.current_marker_seen) {
		*resolution = WALL_SIGN_METADATA_ALREADY_BETA;
		return false;
	}
	if(!legacy_intent && (evidence.legacy || cavewii_created)) {
		*resolution = WALL_SIGN_METADATA_NEEDS_LEGACY_INTENT;
		return false;
	}
	if(!legacy_intent) {
		*resolution = WALL_SIGN_METADATA_REFUSED_UNKNOWN;
		return false;
	}
	return true;
}

/* ---- FH-07: iron chest off Beta id 95 (save version 3) --------------------
 * The fork inherited BLOCK_IRON_CHEST = 95, squatting Beta's own
 * BlockLockedChest id. Version 3 rewrites CaveWii iron chests to the net-new
 * id 200 so a stored 95 means what Beta means by it.
 *
 * Provenance, per instance: EVERY placed iron chest owns a chest-store row
 * from the moment of placement (block_chest.c claims chest_pos[] in the place
 * handler, before any item enters), and the region writer emits every row as
 * a Chest TileEntity compound even when Items is empty. Beta's BlockLockedChest
 * extends Block, not BlockContainer -- it NEVER has a tile entity. So
 * "block 95 with a Chest TE at the same coordinate" proves the port's iron
 * chest regardless of any world-level tag, and "block 95 without one" is left
 * alone (a genuine locked chest -- it faithfully self-despawns at runtime).
 * A CaveWii-created world (generator-tag provenance) additionally rewrites
 * bare 95s: locked chests were never obtainable here, so a TE-less 95 there
 * can only be a corruption remnant of an iron chest.
 *
 * No per-chunk marker and no intent journal, unlike the sign sweep: this
 * rewrite is idempotent (a second pass finds no qualifying 95s), so a crash
 * between regions simply re-runs.
 */

/* Direct-child compound lookup, duplicated from tile_entities_nbt.c's static
 * find_child under the same dependency-light rationale documented there: a
 * chest compound and its item compounds both carry an "id" child, so a
 * recursive nbt_find_by_path would alias them. */
static nbt_node* te_nbt_find_child(const nbt_node* comp, const char* name) {
	if(!comp || comp->type != TAG_COMPOUND || !comp->payload.tag_compound)
		return NULL;
	struct list_head* pos;
	list_for_each(pos, &comp->payload.tag_compound->entry) {
		struct nbt_list* e = list_entry(pos, struct nbt_list, entry);
		nbt_node* n = e->data;
		if(n && n->name && strcmp(n->name, name) == 0)
			return n;
	}
	return NULL;
}

static bool iron_chest_chunk_chest_positions(nbt_node* chunk,
											 int32_t (*pos)[3], int* count) {
	*count = 0;
	nbt_node* te_list = nbt_find_by_path(chunk, ".Level.TileEntities");
	if(!te_list || te_list->type != TAG_LIST || !te_list->payload.tag_list)
		return true; /* no TEs is a valid chunk */
	size_t examined = 0;
	struct list_head* it;
	list_for_each(it, &te_list->payload.tag_list->entry) {
		if(examined++ >= TE_RECORDS_EXAMINED_MAX)
			return false;
		nbt_node* comp = list_entry(it, struct nbt_list, entry)->data;
		nbt_node* id = te_nbt_find_child(comp, "id");
		if(!id || id->type != TAG_STRING || !id->payload.tag_string
		   || strcmp(id->payload.tag_string, "Chest") != 0)
			continue;
		nbt_node* x = te_nbt_find_child(comp, "x");
		nbt_node* y = te_nbt_find_child(comp, "y");
		nbt_node* z = te_nbt_find_child(comp, "z");
		if(!x || x->type != TAG_INT || !y || y->type != TAG_INT || !z
		   || z->type != TAG_INT)
			return false;
		if(*count >= TE_CHEST_RECORDS_MAX)
			return false;
		pos[*count][0] = x->payload.tag_int;
		pos[*count][1] = y->payload.tag_int;
		pos[*count][2] = z->payload.tag_int;
		(*count)++;
	}
	return true;
}

/* Rewrite item-stack id 95 -> 200 in one "Items" TAG_LIST (chest/furnace/
 * dispenser TEs all use the same schema). Malformed entries are skipped, not
 * failed: this runs strictly AFTER block-level evidence authorized it, and a
 * skipped entry is at worst an unmigrated item, never data loss. */
static size_t iron_chest_rewrite_items_list(nbt_node* items) {
	if(!items || items->type != TAG_LIST || !items->payload.tag_list)
		return 0;
	size_t rewritten = 0, examined = 0;
	struct list_head* it;
	list_for_each(it, &items->payload.tag_list->entry) {
		if(examined++ >= TE_ITEM_RECORDS_EXAMINED_MAX)
			break;
		nbt_node* item = list_entry(it, struct nbt_list, entry)->data;
		nbt_node* id = te_nbt_find_child(item, "id");
		if(id && id->type == TAG_SHORT
		   && id->payload.tag_short == (int16_t)BLOCK_LOCKED_CHEST) {
			id->payload.tag_short = (int16_t)BLOCK_IRON_CHEST;
			rewritten++;
		}
	}
	return rewritten;
}

static bool region_iron_chest_migrate_chunk(
	struct region_archive* ra, w_coord_t x, w_coord_t z,
	bool rewrite_unproven_blocks, bool rewrite_item_ids,
	struct iron_chest_migration_stats* stats) {
	nbt_node* chunk = region_migration_read_lossless(ra, x, z);
	if(!chunk)
		return false;
	stats->chunks_scanned++;

	nbt_node* blocks = nbt_find_by_path(chunk, ".Level.Blocks");
	if(!blocks || blocks->type != TAG_BYTE_ARRAY
	   || blocks->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS) {
		nbt_free(chunk);
		return false;
	}

	int32_t chest_pos[TE_CHEST_RECORDS_MAX][3];
	int chest_count = 0;
	if(!iron_chest_chunk_chest_positions(chunk, chest_pos, &chest_count)) {
		nbt_free(chunk);
		return false;
	}

	size_t rewritten_blocks = 0;
	for(size_t index = 0; index < REGION_COLUMN_BLOCKS; index++) {
		if((uint8_t)blocks->payload.tag_byte_array.data[index]
		   != BLOCK_LOCKED_CHEST) /* == 95, the id iron chests squatted */
			continue;
		/* Index layout matches the column store (region_archive.c top):
		 * index = y + (z + x*CHUNK_SIZE) * WORLD_HEIGHT. */
		int local_y = (int)(index % WORLD_HEIGHT);
		int local_z = (int)((index / WORLD_HEIGHT) % CHUNK_SIZE);
		int local_x = (int)(index / ((size_t)WORLD_HEIGHT * CHUNK_SIZE));
		int32_t wx = x * CHUNK_SIZE + local_x;
		int32_t wz = z * CHUNK_SIZE + local_z;
		bool proven = false;
		for(int i = 0; i < chest_count && !proven; i++)
			proven = chest_pos[i][0] == wx && chest_pos[i][1] == local_y
				&& chest_pos[i][2] == wz;
		if(proven || rewrite_unproven_blocks) {
			blocks->payload.tag_byte_array.data[index]
				= (uint8_t)BLOCK_IRON_CHEST;
			rewritten_blocks++;
		}
	}

	size_t rewritten_items = 0;
	if(rewrite_item_ids) {
		nbt_node* te_list = nbt_find_by_path(chunk, ".Level.TileEntities");
		if(te_list && te_list->type == TAG_LIST && te_list->payload.tag_list) {
			size_t examined = 0;
			struct list_head* it;
			list_for_each(it, &te_list->payload.tag_list->entry) {
				if(examined++ >= TE_RECORDS_EXAMINED_MAX)
					break;
				nbt_node* comp = list_entry(it, struct nbt_list, entry)->data;
				rewritten_items += iron_chest_rewrite_items_list(
					te_nbt_find_child(comp, "Items"));
			}
		}
		nbt_node* entities = nbt_find_by_path(chunk, ".Level.Entities");
		if(entities && entities->type == TAG_LIST
		   && entities->payload.tag_list) {
			size_t examined = 0;
			struct list_head* it;
			list_for_each(it, &entities->payload.tag_list->entry) {
				if(examined++ >= TE_RECORDS_EXAMINED_MAX)
					break;
				nbt_node* comp = list_entry(it, struct nbt_list, entry)->data;
				nbt_node* eid = te_nbt_find_child(comp, "id");
				if(!eid || eid->type != TAG_STRING || !eid->payload.tag_string
				   || strcmp(eid->payload.tag_string, "Item") != 0)
					continue;
				nbt_node* stack = te_nbt_find_child(comp, "Item");
				nbt_node* sid = te_nbt_find_child(stack, "id");
				if(sid && sid->type == TAG_SHORT
				   && sid->payload.tag_short == (int16_t)BLOCK_LOCKED_CHEST) {
					sid->payload.tag_short = (int16_t)BLOCK_IRON_CHEST;
					rewritten_items++;
				}
			}
		}
	}

	if(rewritten_blocks == 0 && rewritten_items == 0) {
		nbt_free(chunk);
		return true;
	}
	struct buffer compressed = region_payload_dump(chunk);
	bool success = compressed.data
		&& region_archive_commit_buffer(ra, x, z, &compressed);
	buffer_free(&compressed);
	nbt_free(chunk);
	if(success) {
		stats->blocks_rewritten += rewritten_blocks;
		stats->items_rewritten += rewritten_items;
	}
	return success;
}

static bool region_iron_chest_migrate_directory(
	string_t world_name, enum world_dim dimension,
	bool rewrite_unproven_blocks, bool rewrite_item_ids,
	struct iron_chest_migration_stats* stats) {
	string_t directory;
	if(dimension == WORLD_DIM_OVERWORLD)
		string_init_printf(
			directory, "%s/region", string_get_cstr(world_name));
	else
		string_init_printf(
			directory, "%s/DIM-1/region", string_get_cstr(world_name));

	errno = 0;
	DIR* dir = opendir(string_get_cstr(directory));
	if(!dir) {
		bool absent = errno == ENOENT;
		string_clear(directory);
		return absent;
	}

	bool success = true;
	for(;;) {
		errno = 0;
		struct dirent* entry = readdir(dir);
		if(!entry) {
			if(errno != 0)
				success = false;
			break;
		}
		w_coord_t region_x, region_z;
		if(!region_filename_parse(entry->d_name, &region_x, &region_z))
			continue;
		stats->regions_scanned++;

		struct region_archive archive;
		if(!region_archive_create(
			   &archive, world_name, region_x, region_z, dimension)) {
			success = false;
			break;
		}
		bool region_ok = true;
		for(int local_z = 0; local_z < REGION_SIZE && region_ok; local_z++)
			for(int local_x = 0; local_x < REGION_SIZE; local_x++) {
				w_coord_t chunk_x, chunk_z;
				if(!region_chunk_coord(region_x, local_x, &chunk_x)
				   || !region_chunk_coord(region_z, local_z, &chunk_z)) {
					region_ok = false;
					break;
				}
				bool exists = false;
				if(!region_archive_contains(
					   &archive, chunk_x, chunk_z, &exists)) {
					region_ok = false;
					break;
				}
				if(exists
				   && !region_iron_chest_migrate_chunk(
					   &archive, chunk_x, chunk_z, rewrite_unproven_blocks,
					   rewrite_item_ids, stats)) {
					region_ok = false;
					break;
				}
			}

		bool synced = region_archive_sync(&archive);
		bool closed = region_archive_destroy(&archive);
		if(!region_ok || !synced || !closed) {
			success = false;
			break;
		}
	}
	if(closedir(dir) != 0)
		success = false;
	string_clear(directory);
	return success;
}

bool region_archive_migrate_iron_chest_ids(
	string_t world_name, bool rewrite_unproven_blocks, bool rewrite_item_ids,
	struct iron_chest_migration_stats* stats) {
	assert(world_name && stats);
	region_io_drain_all(); /* directory walk with its own FILE*: see above */
	memset(stats, 0, sizeof(*stats));
	return region_iron_chest_migrate_directory(
			   world_name, WORLD_DIM_OVERWORLD, rewrite_unproven_blocks,
			   rewrite_item_ids, stats)
		&& region_iron_chest_migrate_directory(
			   world_name, WORLD_DIM_NETHER, rewrite_unproven_blocks,
			   rewrite_item_ids, stats);
}

/* FH-17 (save version 4): see the full provenance argument on
 * region_archive_migrate_mob_spawner_tes's declaration (region_archive.h). */

// Positions of every EXISTING "MobSpawner" TE already in this chunk (a real
// Beta import, or an already-migrated instance) -- these are left untouched.
// Mirrors iron_chest_chunk_chest_positions above.
static bool spawner_chunk_te_positions(nbt_node* chunk, int32_t (*pos)[3],
									   int* count) {
	*count = 0;
	nbt_node* te_list = nbt_find_by_path(chunk, ".Level.TileEntities");
	if(!te_list || te_list->type != TAG_LIST || !te_list->payload.tag_list)
		return true; /* no TEs is a valid chunk */
	size_t examined = 0;
	struct list_head* it;
	list_for_each(it, &te_list->payload.tag_list->entry) {
		if(examined++ >= TE_RECORDS_EXAMINED_MAX)
			return false;
		nbt_node* comp = list_entry(it, struct nbt_list, entry)->data;
		nbt_node* id = te_nbt_find_child(comp, "id");
		if(!id || id->type != TAG_STRING || !id->payload.tag_string
		   || strcmp(id->payload.tag_string, "MobSpawner") != 0)
			continue;
		nbt_node* x = te_nbt_find_child(comp, "x");
		nbt_node* y = te_nbt_find_child(comp, "y");
		nbt_node* z = te_nbt_find_child(comp, "z");
		if(!x || x->type != TAG_INT || !y || y->type != TAG_INT || !z
		   || z->type != TAG_INT)
			return false;
		if(*count >= TE_SPAWNER_RECORDS_MAX)
			return false;
		pos[*count][0] = x->payload.tag_int;
		pos[*count][1] = y->payload.tag_int;
		pos[*count][2] = z->payload.tag_int;
		(*count)++;
	}
	return true;
}

/* Append one MobSpawner tile entity ({id:"MobSpawner",x,y,z,EntityId,Delay})
 * to the chunk's REAL (cNBT-parsed, nbt_free-owned) .Level.TileEntities list.
 * Unlike tile_entities_nbt.c's build arena (explicitly never passed to
 * nbt_free -- a standalone dump-only tree, see that file's own big warning
 * comment), every node this migration adds must be individually heap-
 * allocated so a later `nbt_free(chunk)` can walk and free it correctly.
 * Built once on the STACK, then nbt_clone()'d into fresh heap nodes --
 * nbt_clone already deep-copies names/strings via strdup and lists via
 * malloc (source/cNBT/nbt_treeops.c), so this needs no manual malloc
 * bookkeeping of its own. Delay is always 20 (Beta TileEntityMobSpawner()
 * ctor default [740c583] -- there is no prior tick history to synthesize for
 * a save that never had a TE at all). Returns false (no mutation) on
 * allocation failure. */
static bool spawner_append_te(nbt_node* te_list_node, int32_t x, int32_t y,
							  int32_t z, const char* mob_id) {
	assert(te_list_node && te_list_node->type == TAG_LIST
		   && te_list_node->payload.tag_list);

	nbt_node n_id = {.type = TAG_STRING,
					 .name = "id",
					 .payload.tag_string = "MobSpawner"};
	nbt_node n_x = {.type = TAG_INT, .name = "x", .payload.tag_int = x};
	nbt_node n_y = {.type = TAG_INT, .name = "y", .payload.tag_int = y};
	nbt_node n_z = {.type = TAG_INT, .name = "z", .payload.tag_int = z};
	nbt_node n_entity = {.type = TAG_STRING,
						 .name = "EntityId",
						 .payload.tag_string = (char*)mob_id};
	nbt_node n_delay
		= {.type = TAG_SHORT, .name = "Delay", .payload.tag_short = 20};

	struct nbt_list kids = {.data = NULL};
	struct nbt_list l_id = {.data = &n_id};
	struct nbt_list l_x = {.data = &n_x};
	struct nbt_list l_y = {.data = &n_y};
	struct nbt_list l_z = {.data = &n_z};
	struct nbt_list l_entity = {.data = &n_entity};
	struct nbt_list l_delay = {.data = &n_delay};
	INIT_LIST_HEAD(&kids.entry);
	INIT_LIST_HEAD(&l_id.entry);
	INIT_LIST_HEAD(&l_x.entry);
	INIT_LIST_HEAD(&l_y.entry);
	INIT_LIST_HEAD(&l_z.entry);
	INIT_LIST_HEAD(&l_entity.entry);
	INIT_LIST_HEAD(&l_delay.entry);
	list_add_tail(&l_id.entry, &kids.entry);
	list_add_tail(&l_x.entry, &kids.entry);
	list_add_tail(&l_y.entry, &kids.entry);
	list_add_tail(&l_z.entry, &kids.entry);
	list_add_tail(&l_entity.entry, &kids.entry);
	list_add_tail(&l_delay.entry, &kids.entry);

	nbt_node comp
		= {.type = TAG_COMPOUND, .name = NULL, .payload.tag_compound = &kids};

	nbt_node* cloned = nbt_clone(&comp);
	if(!cloned)
		return false;
	struct nbt_list* link = malloc(sizeof(*link));
	if(!link) {
		nbt_free(cloned);
		return false;
	}
	link->data = cloned;
	INIT_LIST_HEAD(&link->entry);
	list_add_tail(&link->entry, &te_list_node->payload.tag_list->entry);
	return true;
}

static bool region_spawner_migrate_chunk(
	struct region_archive* ra, w_coord_t x, w_coord_t z,
	struct mob_spawner_te_migration_stats* stats) {
	nbt_node* chunk = region_migration_read_lossless(ra, x, z);
	if(!chunk)
		return false;
	stats->chunks_scanned++;

	nbt_node* blocks = nbt_find_by_path(chunk, ".Level.Blocks");
	nbt_node* metadata = nbt_find_by_path(chunk, ".Level.Data");
	nbt_node* te_list = nbt_find_by_path(chunk, ".Level.TileEntities");
	if(!blocks || !metadata || !te_list || blocks->type != TAG_BYTE_ARRAY
	   || metadata->type != TAG_BYTE_ARRAY || te_list->type != TAG_LIST
	   || !te_list->payload.tag_list
	   || blocks->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS
	   || metadata->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS / 2) {
		nbt_free(chunk);
		return false;
	}

	int32_t spawner_pos[TE_SPAWNER_RECORDS_MAX][3];
	int spawner_count = 0;
	if(!spawner_chunk_te_positions(chunk, spawner_pos, &spawner_count)) {
		nbt_free(chunk);
		return false;
	}

	size_t synthesized = 0;
	for(size_t index = 0; index < REGION_COLUMN_BLOCKS; index++) {
		if((uint8_t)blocks->payload.tag_byte_array.data[index]
		   != BLOCK_MOB_SPAWNER)
			continue;
		/* Index layout matches the column store (region_archive.c top):
		 * index = y + (z + x*CHUNK_SIZE) * WORLD_HEIGHT. */
		int local_y = (int)(index % WORLD_HEIGHT);
		int local_z = (int)((index / WORLD_HEIGHT) % CHUNK_SIZE);
		int local_x = (int)(index / ((size_t)WORLD_HEIGHT * CHUNK_SIZE));
		int32_t wx = x * CHUNK_SIZE + local_x;
		int32_t wz = z * CHUNK_SIZE + local_z;
		bool has_te = false;
		for(int i = 0; i < spawner_count && !has_te; i++)
			has_te = spawner_pos[i][0] == wx && spawner_pos[i][1] == local_y
				&& spawner_pos[i][2] == wz;
		if(has_te)
			continue; // provenance-safe: real import or already-migrated

		uint8_t old_meta = region_metadata_get(
			metadata->payload.tag_byte_array.data, index);
		const char* mob_id = spawner_mob_to_id(old_meta & 3);
		if(!mob_id || !spawner_append_te(te_list, wx, local_y, wz, mob_id)) {
			nbt_free(chunk);
			return false;
		}
		// Beta's own faithful spawner-block metadata is 0 -- the legacy
		// 2-bit encoding this port used to smuggle the pick into it is now
		// dead (the runtime reads the TE, never metadata), so this is the
		// faithful endpoint, not just a cleanup.
		region_metadata_set(metadata->payload.tag_byte_array.data, index, 0);
		synthesized++;
	}

	if(synthesized == 0) {
		nbt_free(chunk);
		return true;
	}
	struct buffer compressed = region_payload_dump(chunk);
	bool success = compressed.data
		&& region_archive_commit_buffer(ra, x, z, &compressed);
	buffer_free(&compressed);
	nbt_free(chunk);
	if(success)
		stats->spawners_synthesized += synthesized;
	return success;
}

static bool region_spawner_migrate_directory(
	string_t world_name, enum world_dim dimension,
	struct mob_spawner_te_migration_stats* stats) {
	string_t directory;
	if(dimension == WORLD_DIM_OVERWORLD)
		string_init_printf(
			directory, "%s/region", string_get_cstr(world_name));
	else
		string_init_printf(
			directory, "%s/DIM-1/region", string_get_cstr(world_name));

	errno = 0;
	DIR* dir = opendir(string_get_cstr(directory));
	if(!dir) {
		bool absent = errno == ENOENT;
		string_clear(directory);
		return absent;
	}

	bool success = true;
	for(;;) {
		errno = 0;
		struct dirent* entry = readdir(dir);
		if(!entry) {
			if(errno != 0)
				success = false;
			break;
		}
		w_coord_t region_x, region_z;
		if(!region_filename_parse(entry->d_name, &region_x, &region_z))
			continue;
		stats->regions_scanned++;

		struct region_archive archive;
		if(!region_archive_create(
			   &archive, world_name, region_x, region_z, dimension)) {
			success = false;
			break;
		}
		bool region_ok = true;
		for(int local_z = 0; local_z < REGION_SIZE && region_ok; local_z++)
			for(int local_x = 0; local_x < REGION_SIZE; local_x++) {
				w_coord_t chunk_x, chunk_z;
				if(!region_chunk_coord(region_x, local_x, &chunk_x)
				   || !region_chunk_coord(region_z, local_z, &chunk_z)) {
					region_ok = false;
					break;
				}
				bool exists = false;
				if(!region_archive_contains(
					   &archive, chunk_x, chunk_z, &exists)) {
					region_ok = false;
					break;
				}
				if(exists
				   && !region_spawner_migrate_chunk(
					   &archive, chunk_x, chunk_z, stats)) {
					region_ok = false;
					break;
				}
			}

		bool synced = region_archive_sync(&archive);
		bool closed = region_archive_destroy(&archive);
		if(!region_ok || !synced || !closed) {
			success = false;
			break;
		}
	}
	if(closedir(dir) != 0)
		success = false;
	string_clear(directory);
	return success;
}

bool region_archive_migrate_mob_spawner_tes(
	string_t world_name, struct mob_spawner_te_migration_stats* stats) {
	assert(world_name && stats);
	region_io_drain_all(); /* directory walk with its own FILE*: see above */
	memset(stats, 0, sizeof(*stats));
	return region_spawner_migrate_directory(
			   world_name, WORLD_DIM_OVERWORLD, stats)
		&& region_spawner_migrate_directory(
			   world_name, WORLD_DIM_NETHER, stats);
}

/* ---- IMP-MIGRATE-FAST: one read-only survey for save versions 2-4 ---------
 * See region_archive_migration_survey's declaration (region_archive.h) for the
 * contract. Measured on the Wii (tmp/jobs/hw1023a/IMPORT-RCA.md Finding 1):
 * a Beta import read and inflated every record THREE times, in header (z,x)
 * order, each a random SD seek, to prove that nothing needed to change --
 * ~150 s for a 6.5k-chunk world. The survey reads each record once, in
 * file-offset order through a bounded window, parses it once, and evaluates
 * every stage's per-chunk predicate on that one tree.
 *
 * EXACTNESS (T1). The survey only ever ALLOWS a stage to be skipped when it
 * proves that stage's staged pass would succeed without writing a byte:
 *  - every predicate below mirrors its staged chunk function line for line
 *    (same nodes, same type/length checks, same TE record limits);
 *  - the record bytes are the same framed record region_read_record returns
 *    (same sector range, same partial-tail byte count, same framing checks)
 *    and are decoded by the same region_record_parse;
 *  - anything the survey cannot decide (an open/dir/IO/allocation failure, a
 *    handle with deferred writes) clears `valid`, and every stage then runs
 *    its unchanged staged pass.
 * A failing or writing stage always runs its staged pass, so failures, writes,
 * stats, per-chunk markers, copy-on-write commits and region syncs are the
 * staged code's own. */

#define REGION_SURVEY_WINDOW_MAX (256u * 1024u)
#define REGION_SURVEY_WINDOW_MIN (32u * 1024u)

struct region_survey_window {
	uint8_t* buf;
	size_t cap;
	uint64_t start; /* file byte offset of buf[0] */
	size_t len;		/* bytes buf holds */
	bool eof;		/* the fill that produced buf was short */
};

struct region_survey_entry {
	uint32_t offset;
	uint16_t index;
	uint8_t sectors;
};

static int region_survey_entry_cmp(const void* a, const void* b) {
	const struct region_survey_entry* x = a;
	const struct region_survey_entry* y = b;
	if(x->offset != y->offset)
		return x->offset < y->offset ? -1 : 1;
	return x->index < y->index ? -1 : (x->index > y->index);
}

/* Serve one framed record exactly as region_read_record would read it:
 * `*got` is the number of bytes a byte-count fread of sectors*4096 bytes at
 * offset*4096 would return (short only at end of file), and the same framing
 * checks apply. On success *record points at the record (into the window, or
 * into *owned for a record larger than the window; caller frees *owned). */
static bool region_survey_record(FILE* f, struct region_survey_window* w,
	uint32_t offset, uint32_t sectors, const uint8_t** record,
	uint32_t* length, uint8_t* type, uint8_t** owned) {
	*record = NULL;
	*owned = NULL;
	if(sectors == 0 || offset > (uint32_t)(LONG_MAX / REGION_SECTOR_SIZE))
		return false;
	size_t alloc_bytes = (size_t)sectors * REGION_SECTOR_SIZE;
	uint64_t pos = (uint64_t)offset * REGION_SECTOR_SIZE;
	const uint8_t* bytes;
	size_t got;
	if(!w->buf || alloc_bytes > w->cap) {
		uint8_t* buf = malloc(alloc_bytes);
		if(!buf) {
			errno = NBT_EMEM;
			return false;
		}
		clearerr(f);
		if(fseek(f, (long)pos, SEEK_SET) != 0) {
			free(buf);
			return false;
		}
		got = region_io_fread(buf, 1, alloc_bytes, f);
		*owned = buf;
		bytes = buf;
	} else {
		bool inside = w->len > 0 && pos >= w->start
			&& (pos + alloc_bytes <= w->start + w->len
				|| (w->eof && pos <= w->start + w->len));
		if(!inside) {
			clearerr(f);
			w->len = 0;
			w->eof = false;
			if(fseek(f, (long)pos, SEEK_SET) != 0)
				return false;
			w->start = pos;
			w->len = region_io_fread(w->buf, 1, w->cap, f);
			w->eof = w->len < w->cap;
			/* A read error (not end of file) is never treated as a short
			 * file: fail this record and let the staged pass decide. */
			if(ferror(f)) {
				w->len = 0;
				w->eof = false;
				return false;
			}
		}
		size_t avail = (size_t)(w->start + w->len - pos);
		got = avail < alloc_bytes ? avail : alloc_bytes;
		bytes = w->buf + (size_t)(pos - w->start);
	}
	if(got < 5) {
		free(*owned);
		*owned = NULL;
		return false;
	}
	uint32_t len = conv_u32_native((uint8_t*)bytes);
	uint8_t t = bytes[4];
	if(len < 2 || (t != 1 && t != 2) || (size_t)len > got - 4) {
		free(*owned);
		*owned = NULL;
		return false;
	}
	*record = bytes;
	*length = len;
	*type = t;
	return true;
}

/* region_migration_read_lossless's predicate on an already-parsed chunk:
 *   exact = item_nbt_clone_lossless(chunk);
 *   safe  = exact && item_nbt_scope_writable(chunk)
 *           && item_nbt_equal(chunk, exact)
 * without the deep clone. When item_nbt_scope_writable(chunk) holds for a
 * parsed tree, its retained image IS nbt_dump_binary(item_nbt_clone_lossless(
 * chunk)) -- the certificate region_archive_set_chunk's no-op compare already
 * relies on (see item_nbt_scope_image) -- so item_nbt_equal(chunk, exact)
 * reduces to "chunk dumps to the image". A constructed tree (no image) keeps
 * the original clone compare. Test builds also evaluate the original predicate
 * and assert that both agree on every chunk surveyed. */
static bool region_survey_lossless(nbt_node* chunk) {
	bool safe;
	const unsigned char* image = NULL;
	size_t image_len = 0;
	if(!item_nbt_scope_writable(chunk)) {
		safe = false;
	} else if(item_nbt_scope_image(chunk, &image, &image_len)) {
		struct buffer dump
			= nbt_dump_binary_pooled(chunk, REGION_CHUNK_NBT_SIZE_HINT);
		safe = dump.data && dump.len == image_len
			&& !memcmp(dump.data, image, image_len);
		buffer_free(&dump);
	} else {
		nbt_node* exact = item_nbt_clone_lossless(chunk);
		safe = exact && item_nbt_equal(chunk, exact);
		nbt_free(exact);
	}
#ifdef CAVEWII_REGION_ARCHIVE_TEST
	{
		nbt_node* exact = item_nbt_clone_lossless(chunk);
		bool reference = exact && item_nbt_scope_writable(chunk)
			&& item_nbt_equal(chunk, exact);
		nbt_free(exact);
		assert(reference == safe);
	}
#endif
	return safe;
}

/* One parsed chunk -> every stage's verdict. Each block mirrors the staged
 * chunk function named in its comment; a "failed" verdict is exactly a
 * `return false` of that function before any write. */
static void region_survey_chunk(nbt_node* chunk, w_coord_t x, w_coord_t z,
								struct region_migration_survey* out) {
	/* v2: region_wall_sign_inspect_chunk (after its successful read). */
	if(!out->ws_failed) {
		bool marker_current = false;
		if(!region_wall_sign_marker_current(chunk, &marker_current)) {
			out->ws_failed = true;
		} else if(marker_current) {
			out->ws_current_marker_seen = true;
		} else {
			nbt_node* blocks = nbt_find_by_path(chunk, ".Level.Blocks");
			nbt_node* metadata = nbt_find_by_path(chunk, ".Level.Data");
			if(!blocks || !metadata || blocks->type != TAG_BYTE_ARRAY
			   || metadata->type != TAG_BYTE_ARRAY
			   || blocks->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS
			   || metadata->payload.tag_byte_array.length
				   != REGION_COLUMN_BLOCKS / 2) {
				out->ws_failed = true;
			} else if(!region_wall_sign_chunk_beta_proven(
						  chunk,
						  (const uint8_t*)blocks->payload.tag_byte_array.data,
						  (const uint8_t*)
							  metadata->payload.tag_byte_array.data)) {
				for(size_t index = 0; index < REGION_COLUMN_BLOCKS; index++) {
					if(blocks->payload.tag_byte_array.data[index] != BLOCK_SIGN)
						continue;
					out->ws_wall_sign_seen = true;
					uint8_t m = region_metadata_get(
						metadata->payload.tag_byte_array.data, index);
					if(m == 2 || m == 3)
						out->ws_beta = true;
					else if(m == 6 || m == 7)
						out->ws_legacy = true;
				}
			}
		}
	}

	if(out->iron_failed && out->spawner_failed)
		return;
	/* v3 and v4 both read through region_migration_read_lossless. */
	if(!region_survey_lossless(chunk)) {
		out->iron_failed = true;
		out->spawner_failed = true;
		return;
	}

	/* v3: region_iron_chest_migrate_chunk. Counts every rewrite candidate
	 * under each flag, so any flag pair the caller passes is decided. */
	if(!out->iron_failed) {
		nbt_node* blocks = nbt_find_by_path(chunk, ".Level.Blocks");
		int32_t chest_pos[TE_CHEST_RECORDS_MAX][3];
		int chest_count = 0;
		if(!blocks || blocks->type != TAG_BYTE_ARRAY
		   || blocks->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS
		   || !iron_chest_chunk_chest_positions(chunk, chest_pos,
												&chest_count)) {
			out->iron_failed = true;
		} else {
			for(size_t index = 0; index < REGION_COLUMN_BLOCKS; index++) {
				if((uint8_t)blocks->payload.tag_byte_array.data[index]
				   != BLOCK_LOCKED_CHEST)
					continue;
				int local_y = (int)(index % WORLD_HEIGHT);
				int local_z = (int)((index / WORLD_HEIGHT) % CHUNK_SIZE);
				int local_x
					= (int)(index / ((size_t)WORLD_HEIGHT * CHUNK_SIZE));
				int32_t wx = x * CHUNK_SIZE + local_x;
				int32_t wz = z * CHUNK_SIZE + local_z;
				bool proven = false;
				for(int i = 0; i < chest_count && !proven; i++)
					proven = chest_pos[i][0] == wx
						&& chest_pos[i][1] == local_y && chest_pos[i][2] == wz;
				if(proven)
					out->iron_proven_blocks++;
				else
					out->iron_bare_blocks++;
			}
			/* The rewrite_item_ids walk (it never fails: see the staged
			 * code and iron_chest_rewrite_items_list). */
			nbt_node* te_list = nbt_find_by_path(chunk, ".Level.TileEntities");
			if(te_list && te_list->type == TAG_LIST
			   && te_list->payload.tag_list) {
				size_t examined = 0;
				struct list_head* it;
				list_for_each(it, &te_list->payload.tag_list->entry) {
					if(examined++ >= TE_RECORDS_EXAMINED_MAX)
						break;
					nbt_node* comp
						= list_entry(it, struct nbt_list, entry)->data;
					nbt_node* items = te_nbt_find_child(comp, "Items");
					if(!items || items->type != TAG_LIST
					   || !items->payload.tag_list)
						continue;
					size_t item_examined = 0;
					struct list_head* jt;
					list_for_each(jt, &items->payload.tag_list->entry) {
						if(item_examined++ >= TE_ITEM_RECORDS_EXAMINED_MAX)
							break;
						nbt_node* item
							= list_entry(jt, struct nbt_list, entry)->data;
						nbt_node* id = te_nbt_find_child(item, "id");
						if(id && id->type == TAG_SHORT
						   && id->payload.tag_short
							   == (int16_t)BLOCK_LOCKED_CHEST)
							out->iron_items++;
					}
				}
			}
			nbt_node* entities = nbt_find_by_path(chunk, ".Level.Entities");
			if(entities && entities->type == TAG_LIST
			   && entities->payload.tag_list) {
				size_t examined = 0;
				struct list_head* it;
				list_for_each(it, &entities->payload.tag_list->entry) {
					if(examined++ >= TE_RECORDS_EXAMINED_MAX)
						break;
					nbt_node* comp
						= list_entry(it, struct nbt_list, entry)->data;
					nbt_node* eid = te_nbt_find_child(comp, "id");
					if(!eid || eid->type != TAG_STRING
					   || !eid->payload.tag_string
					   || strcmp(eid->payload.tag_string, "Item") != 0)
						continue;
					nbt_node* stack = te_nbt_find_child(comp, "Item");
					nbt_node* sid = te_nbt_find_child(stack, "id");
					if(sid && sid->type == TAG_SHORT
					   && sid->payload.tag_short
						   == (int16_t)BLOCK_LOCKED_CHEST)
						out->iron_items++;
				}
			}
		}
	}

	/* v4: region_spawner_migrate_chunk. */
	if(!out->spawner_failed) {
		nbt_node* blocks = nbt_find_by_path(chunk, ".Level.Blocks");
		nbt_node* metadata = nbt_find_by_path(chunk, ".Level.Data");
		nbt_node* te_list = nbt_find_by_path(chunk, ".Level.TileEntities");
		int32_t spawner_pos[TE_SPAWNER_RECORDS_MAX][3];
		int spawner_count = 0;
		if(!blocks || !metadata || !te_list || blocks->type != TAG_BYTE_ARRAY
		   || metadata->type != TAG_BYTE_ARRAY || te_list->type != TAG_LIST
		   || !te_list->payload.tag_list
		   || blocks->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS
		   || metadata->payload.tag_byte_array.length
			   != REGION_COLUMN_BLOCKS / 2
		   || !spawner_chunk_te_positions(chunk, spawner_pos,
										  &spawner_count)) {
			out->spawner_failed = true;
		} else {
			for(size_t index = 0; index < REGION_COLUMN_BLOCKS; index++) {
				if((uint8_t)blocks->payload.tag_byte_array.data[index]
				   != BLOCK_MOB_SPAWNER)
					continue;
				int local_y = (int)(index % WORLD_HEIGHT);
				int local_z = (int)((index / WORLD_HEIGHT) % CHUNK_SIZE);
				int local_x
					= (int)(index / ((size_t)WORLD_HEIGHT * CHUNK_SIZE));
				int32_t wx = x * CHUNK_SIZE + local_x;
				int32_t wz = z * CHUNK_SIZE + local_z;
				bool has_te = false;
				for(int i = 0; i < spawner_count && !has_te; i++)
					has_te = spawner_pos[i][0] == wx
						&& spawner_pos[i][1] == local_y
						&& spawner_pos[i][2] == wz;
				if(!has_te)
					out->spawners_missing_te++;
			}
		}
	}
}

struct region_survey_file {
	w_coord_t x, z;
	enum world_dim dimension;
};

/* Append every parseable region file name of one dimension. False only for
 * a directory error the staged walk would also report (absent is fine). */
static bool region_survey_list(string_t world_name, enum world_dim dimension,
							   struct region_survey_file** files, size_t* n,
							   size_t* cap) {
	string_t directory;
	if(dimension == WORLD_DIM_OVERWORLD)
		string_init_printf(
			directory, "%s/region", string_get_cstr(world_name));
	else
		string_init_printf(
			directory, "%s/DIM-1/region", string_get_cstr(world_name));
	errno = 0;
	DIR* dir = opendir(string_get_cstr(directory));
	bool absent = !dir && errno == ENOENT;
	string_clear(directory);
	if(!dir)
		return absent;
	bool success = true;
	for(;;) {
		errno = 0;
		struct dirent* entry = readdir(dir);
		if(!entry) {
			if(errno != 0)
				success = false;
			break;
		}
		w_coord_t region_x, region_z;
		if(!region_filename_parse(entry->d_name, &region_x, &region_z))
			continue;
		if(*n == *cap) {
			size_t next = *cap ? *cap * 2 : 16;
			struct region_survey_file* grown
				= realloc(*files, next * sizeof(**files));
			if(!grown) {
				success = false;
				break;
			}
			*files = grown;
			*cap = next;
		}
		(*files)[(*n)++] = (struct region_survey_file) {
			.x = region_x, .z = region_z, .dimension = dimension};
	}
	if(closedir(dir) != 0)
		success = false;
	return success;
}

void region_archive_migration_survey(string_t world_name,
	struct region_migration_survey* out,
	void (*progress)(uint32_t permille, void* ctx), void* ctx) {
	assert(world_name && out);
	memset(out, 0, sizeof(*out));
	region_io_drain_all(); /* directory walk with its own FILE*: see above */
	if(progress)
		progress(0, ctx);

	struct region_survey_file* files = NULL;
	size_t n_files = 0, cap_files = 0;
	if(!region_survey_list(world_name, WORLD_DIM_OVERWORLD, &files, &n_files,
						   &cap_files)
	   || !region_survey_list(world_name, WORLD_DIM_NETHER, &files, &n_files,
							  &cap_files)) {
		free(files);
		return; /* valid stays false: the staged passes decide */
	}

	/* The window is a speed aid only: without one every record is read on
	 * its own (same bytes, same checks). */
	struct region_survey_window window = {0};
	for(size_t cap = REGION_SURVEY_WINDOW_MAX;
		cap >= REGION_SURVEY_WINDOW_MIN && !window.buf; cap /= 2) {
		window.buf = malloc(cap);
		if(window.buf)
			window.cap = cap;
	}
	struct region_survey_entry* entries
		= malloc(sizeof(*entries) * REGION_SIZE * REGION_SIZE);
	bool valid = entries != NULL;

	for(size_t f = 0; f < n_files && valid; f++) {
		struct region_archive archive;
		if(!region_archive_create(&archive, world_name, files[f].x,
								  files[f].z, files[f].dimension)) {
			valid = false;
			break;
		}
		out->regions_scanned++;
		/* A fresh handle has no deferred writes; refuse to guess if not. */
		if(!archive.file
		   || (s_rio_enabled
			   && __atomic_load_n(&archive.rio_incomplete, __ATOMIC_ACQUIRE)))
			valid = false;

		size_t n_entries = 0;
		for(int i = 0; valid && i < REGION_SIZE * REGION_SIZE; i++) {
			uint32_t offset = archive.offsets[i] >> 8;
			uint32_t sectors = archive.offsets[i] & 0xFF;
			if(!CHUNK_EXISTS(offset, sectors))
				continue;
			entries[n_entries++] = (struct region_survey_entry) {
				.offset = offset,
				.index = (uint16_t)i,
				.sectors = (uint8_t)sectors};
		}
		/* File order: one forward sweep instead of a seek per record. */
		qsort(entries, n_entries, sizeof(*entries), region_survey_entry_cmp);
		window.len = 0;
		window.eof = false;

		for(size_t k = 0; valid && k < n_entries; k++) {
			int local_x = entries[k].index % REGION_SIZE;
			int local_z = entries[k].index / REGION_SIZE;
			w_coord_t chunk_x, chunk_z;
			if(!region_chunk_coord(files[f].x, local_x, &chunk_x)
			   || !region_chunk_coord(files[f].z, local_z, &chunk_z)) {
				valid = false;
				break;
			}
			const uint8_t* record = NULL;
			uint8_t* owned = NULL;
			uint32_t length = 0;
			uint8_t type = 0;
			tps_note(region_tps_observe, TPS_ENTER, TPS_REGION_READ);
			ptime_t read_start = region_work_start();
			bool read_ok = region_survey_record(archive.file, &window,
				entries[k].offset, entries[k].sectors, &record, &length,
				&type, &owned);
			region_work_end(0, read_start);
			tps_note(region_tps_observe, TPS_LEAVE, TPS_REGION_READ);
			nbt_node* chunk = read_ok
				? region_record_parse(record, length, type, chunk_x, chunk_z, true, NULL, NULL)
				: NULL;
			free(owned);
			if(!chunk) {
				/* Every staged pass would fail on this read (or the survey
				 * ran out of memory): every stage runs its staged pass. */
				valid = false;
				break;
			}
			out->chunks_scanned++;
			region_survey_chunk(chunk, chunk_x, chunk_z, out);
			nbt_free(chunk);
			if(out->ws_failed && out->iron_failed && out->spawner_failed) {
				valid = false; /* nothing left to prove */
				break;
			}
			if(progress && (k & 15) == 15)
				progress((uint32_t)((f * 1000u
									 + (k + 1) * 1000u / n_entries)
									/ n_files),
						 ctx);
		}
		if(!region_archive_destroy(&archive))
			valid = false;
		/* UI09 r2 (Sol R-UI09a P2-3): a file counts as checked only when
		 * every chunk in it was read; an aborted read reports no more (the
		 * last file's completion used to say 100% over unchecked chunks). */
		if(progress && valid)
			progress((uint32_t)((f + 1) * 1000u / n_files), ctx);
	}
	free(entries);
	free(window.buf);
	free(files);
	out->valid = valid;
}

bool region_archive_prepare_wall_sign_metadata_surveyed(
	string_t world_name, bool cavewii_created, bool legacy_intent,
	struct region_migration_survey* survey,
	enum wall_sign_metadata_resolution* resolution,
	struct wall_sign_metadata_migration_stats* stats) {
	assert(world_name && resolution && stats);
	if(survey && survey->valid && !survey->ws_failed) {
		struct wall_sign_metadata_evidence evidence = {
			.beta = survey->ws_beta,
			.legacy = survey->ws_legacy,
			.wall_sign_seen = survey->ws_wall_sign_seen,
			.current_marker_seen = survey->ws_current_marker_seen,
		};
		enum wall_sign_metadata_resolution decided;
		if(!region_wall_sign_resolve(&evidence, cavewii_created,
									 legacy_intent, &decided)) {
			/* The staged inspect pass scans every region and every existing
			 * chunk of a world it does not fail on, then decides this. */
			memset(stats, 0, sizeof(*stats));
			stats->regions_scanned = survey->regions_scanned;
			stats->chunks_scanned = survey->chunks_scanned;
			*resolution = decided;
			return true;
		}
	}
	if(survey)
		survey->valid = false; /* the staged pass may write */
	return region_archive_prepare_wall_sign_metadata(
		world_name, cavewii_created, legacy_intent, resolution, stats);
}

bool region_archive_migrate_iron_chest_ids_surveyed(
	string_t world_name, bool rewrite_unproven_blocks, bool rewrite_item_ids,
	struct region_migration_survey* survey,
	struct iron_chest_migration_stats* stats) {
	assert(world_name && stats);
	if(survey && survey->valid && !survey->iron_failed
	   && survey->iron_proven_blocks == 0
	   && (!rewrite_unproven_blocks || survey->iron_bare_blocks == 0)
	   && (!rewrite_item_ids || survey->iron_items == 0)) {
		memset(stats, 0, sizeof(*stats));
		stats->regions_scanned = survey->regions_scanned;
		stats->chunks_scanned = survey->chunks_scanned;
		return true;
	}
	if(survey)
		survey->valid = false; /* the staged pass may write */
	return region_archive_migrate_iron_chest_ids(
		world_name, rewrite_unproven_blocks, rewrite_item_ids, stats);
}

bool region_archive_migrate_mob_spawner_tes_surveyed(
	string_t world_name, struct region_migration_survey* survey,
	struct mob_spawner_te_migration_stats* stats) {
	assert(world_name && stats);
	if(survey && survey->valid && !survey->spawner_failed
	   && survey->spawners_missing_te == 0) {
		memset(stats, 0, sizeof(*stats));
		stats->regions_scanned = survey->regions_scanned;
		stats->chunks_scanned = survey->chunks_scanned;
		return true;
	}
	if(survey)
		survey->valid = false; /* the staged pass may write */
	return region_archive_migrate_mob_spawner_tes(world_name, stats);
}

/* PAR-BED-META (save version 5): see region_archive_migrate_bed_metadata's
 * declaration (region_archive.h) for the provenance and idempotency argument.
 * Same copy-on-write, per-chunk-marker shape as the wall-sign sweep. */
#define BED_METADATA_VERSION 5
#define BED_METADATA_MARKER ".Level.CaveWiiBedMetadataVersion"

static bool region_bed_marker_current(nbt_node* chunk, bool* current) {
	assert(chunk && current);
	nbt_node* marker = nbt_find_by_path(chunk, BED_METADATA_MARKER);
	if(!marker) {
		*current = false;
		return true;
	}
	if(marker->type != TAG_BYTE || marker->payload.tag_byte < 0
	   || marker->payload.tag_byte > BED_METADATA_VERSION)
		return false;
	*current = marker->payload.tag_byte == BED_METADATA_VERSION;
	return true;
}

static bool region_bed_stamp_chunk(nbt_node* chunk) {
	nbt_node* marker = nbt_find_by_path(chunk, BED_METADATA_MARKER);
	if(marker) {
		if(marker->type != TAG_BYTE)
			return false;
		marker->payload.tag_byte = BED_METADATA_VERSION;
		return true;
	}
	nbt_node* level = nbt_find_by_path(chunk, ".Level");
	if(!level || level->type != TAG_COMPOUND || !level->payload.tag_compound)
		return false;
	marker = calloc(1, sizeof(*marker));
	struct nbt_list* entry = malloc(sizeof(*entry));
	const char name[] = "CaveWiiBedMetadataVersion";
	char* marker_name = malloc(sizeof(name));
	if(!marker || !entry || !marker_name) {
		free(marker);
		free(entry);
		free(marker_name);
		return false;
	}
	memcpy(marker_name, name, sizeof(name));
	marker->type = TAG_BYTE;
	marker->name = marker_name;
	marker->payload.tag_byte = BED_METADATA_VERSION;
	entry->data = marker;
	list_add_tail(&entry->entry, &level->payload.tag_compound->entry);
	return true;
}

static bool region_bed_migrate_chunk(struct region_archive* ra, w_coord_t x,
									 w_coord_t z,
									 struct bed_metadata_migration_stats* stats) {
	nbt_node* chunk = region_migration_read_lossless(ra, x, z);
	if(!chunk)
		return false;
	stats->chunks_scanned++;

	bool marker_current = false;
	if(!region_bed_marker_current(chunk, &marker_current)) {
		nbt_free(chunk);
		return false;
	}
	if(marker_current) {
		/* Already converted by an earlier, interrupted pass: never twice
		 * (legacy 4 -> Beta 3 would decode as legacy -Z on a second run). */
		stats->chunks_already_marked++;
		nbt_free(chunk);
		return true;
	}

	nbt_node* blocks = nbt_find_by_path(chunk, ".Level.Blocks");
	nbt_node* metadata = nbt_find_by_path(chunk, ".Level.Data");
	if(!blocks || !metadata || blocks->type != TAG_BYTE_ARRAY
	   || metadata->type != TAG_BYTE_ARRAY
	   || blocks->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS
	   || metadata->payload.tag_byte_array.length != REGION_COLUMN_BLOCKS / 2) {
		nbt_free(chunk);
		return false;
	}

	size_t rewritten = 0;
	for(size_t index = 0; index < REGION_COLUMN_BLOCKS; index++) {
		if(blocks->payload.tag_byte_array.data[index] != BLOCK_BED)
			continue;
		stats->beds_seen++;
		uint8_t old_meta
			= region_metadata_get(metadata->payload.tag_byte_array.data, index);
		uint8_t new_meta = bed_meta_from_legacy(old_meta);
		if(new_meta != old_meta) {
			region_metadata_set(metadata->payload.tag_byte_array.data, index,
								new_meta);
			rewritten++;
		}
	}
	if(rewritten == 0) {
		/* Identity for every bed here (+Z/-Z beds, or none): nothing to
		 * write, and a re-run is the same identity. */
		nbt_free(chunk);
		return true;
	}

	/* Marker and converted nibbles commit in ONE copy-on-write record: after
	 * a crash either the old payload (unmarked, converted on retry) or the
	 * new one (marked, skipped on retry) is durable -- never half of each. */
	if(!region_bed_stamp_chunk(chunk)) {
		nbt_free(chunk);
		return false;
	}
	struct buffer compressed = region_payload_dump(chunk);
	bool success = compressed.data
		&& region_archive_commit_buffer(ra, x, z, &compressed);
	buffer_free(&compressed);
	nbt_free(chunk);
	if(success)
		stats->beds_rewritten += rewritten;
	return success;
}

static bool region_bed_migrate_directory(
	string_t world_name, enum world_dim dimension,
	struct bed_metadata_migration_stats* stats) {
	string_t directory;
	if(dimension == WORLD_DIM_OVERWORLD)
		string_init_printf(
			directory, "%s/region", string_get_cstr(world_name));
	else
		string_init_printf(
			directory, "%s/DIM-1/region", string_get_cstr(world_name));

	errno = 0;
	DIR* dir = opendir(string_get_cstr(directory));
	if(!dir) {
		bool absent = errno == ENOENT;
		string_clear(directory);
		return absent;
	}

	bool success = true;
	for(;;) {
		errno = 0;
		struct dirent* entry = readdir(dir);
		if(!entry) {
			if(errno != 0)
				success = false;
			break;
		}
		w_coord_t region_x, region_z;
		if(!region_filename_parse(entry->d_name, &region_x, &region_z))
			continue;
		stats->regions_scanned++;

		struct region_archive archive;
		if(!region_archive_create(
			   &archive, world_name, region_x, region_z, dimension)) {
			success = false;
			break;
		}
		bool region_ok = true;
		for(int local_z = 0; local_z < REGION_SIZE && region_ok; local_z++)
			for(int local_x = 0; local_x < REGION_SIZE; local_x++) {
				w_coord_t chunk_x, chunk_z;
				if(!region_chunk_coord(region_x, local_x, &chunk_x)
				   || !region_chunk_coord(region_z, local_z, &chunk_z)) {
					region_ok = false;
					break;
				}
				bool exists = false;
				if(!region_archive_contains(
					   &archive, chunk_x, chunk_z, &exists)) {
					region_ok = false;
					break;
				}
				if(exists
				   && !region_bed_migrate_chunk(
					   &archive, chunk_x, chunk_z, stats)) {
					region_ok = false;
					break;
				}
			}

		bool synced = region_archive_sync(&archive);
		bool closed = region_archive_destroy(&archive);
		if(!region_ok || !synced || !closed) {
			success = false;
			break;
		}
	}
	if(closedir(dir) != 0)
		success = false;
	string_clear(directory);
	return success;
}

bool region_archive_migrate_bed_metadata(
	string_t world_name, struct bed_metadata_migration_stats* stats) {
	assert(world_name && stats);
	region_io_drain_all(); /* directory walk with its own FILE*: see above */
	memset(stats, 0, sizeof(*stats));
	return region_bed_migrate_directory(world_name, WORLD_DIM_OVERWORLD, stats)
		&& region_bed_migrate_directory(world_name, WORLD_DIM_NETHER, stats);
}

#ifdef CAVEWII_REGION_ARCHIVE_TEST
/* A2-SNAPSHOT (FLAKES.md, test_a2_transfer_transaction restore rows): block
 * until the save helper has nothing left to do that could touch the card --
 * no publication running or queued (s_io_current / s_io_count), no deferred
 * op running (s_rio_running) and none runnable in the FIFO. A deferred op
 * parked FAILED waits for the server to re-arm it and touches no file; ops
 * queued behind a test hold do not start. Both count as idle, so this never
 * waits on the caller itself. region_archive_io_busy() alone misses queued
 * work and the gap between two ops. Pure wait: unlike the world barriers it
 * reconciles nothing, so the server state the test checks is unchanged. Kept
 * at the end of the file so no Wii line number moves. */
void region_archive_test_io_wait_idle(void) {
	if(!s_io_started)
		return;
	thread_mutex_lock(&s_io_lock);
	for(;;) {
		bool running_op = s_rio_running
			&& __atomic_load_n(&s_rio_running->state, __ATOMIC_ACQUIRE)
				!= RIO_OP_FAILED;
		if(!s_io_count && !s_io_current && !running_op
		   && !rio_runnable_locked())
			break;
		thread_cond_wait(&s_io_idle, &s_io_lock);
	}
	thread_mutex_unlock(&s_io_lock);
}
#endif
