/*
	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* CKPT-ORDER: the live-world checkpoint's UNDO journal (`ckpt_undo.dat`).
 *
 * A checkpoint writes N chunk records and then level.dat. Beta writes them
 * with no relation between them (World.saveWorld, World.java:278-297, and
 * ChunkProviderLoadOrGenerate.saveChunk:129-137 swallows a chunk IOException),
 * so a failed or cut save leaves a picked-up item both in the saved inventory
 * and on the saved ground, or in neither. This journal makes the pass
 * all-or-nothing. It changes no world rule and no file format.
 *
 *   header   "CVXUNDO1", crc32 of the on-disk level.dat when the pass began,
 *            crc32 of those 12 bytes
 *   entries  one per chunk the pass writes, appended the FIRST time the pass
 *            reaches region_archive_commit_buffer for it: the stored record's
 *            raw framed bytes, any type (or ABSENT / OPAQUE), with a crc
 *
 * I1: an entry is fsynced before the region index may name the new record
 *     (the publication hook), and payloads are copy-on-write.
 * I2: level.dat is written only after every chunk is durable.
 * So: level.dat still has the header's crc  => put every entry back (old
 *     image); level.dat differs => the pass completed, the journal is dead.
 * A torn tail entry belongs to a chunk that was never published. The name
 * `checkpoint.journal` is NOT used: checkpoint_journal_guard.c refuses worlds
 * that carry an unresolved one. */
#ifndef CKPT_UNDO_H
#define CKPT_UNDO_H

#include <m-lib/m-string.h>
#include <stdbool.h>
#include <stdint.h>

#include "../world.h"

struct region_archive;
struct level_archive;

#define CKPT_UNDO_NAME "ckpt_undo.dat"

/* crc32 of a whole file. false: cannot be read (*missing says ENOENT; any
 * other error, EIO included, is NOT "missing"). */
bool ckpt_undo_file_crc(const char* path, uint32_t* crc, bool* missing);
/* Start capturing. The caller has synced the regions and settled level.dat.
 * false: nothing was created and nothing is captured. */
bool ckpt_undo_begin(string_t world_dir, uint32_t level_crc);
/* Stop capturing (hooks inert), keep the file. */
void ckpt_undo_suspend(void);
/* The pass committed: stop capturing and remove the file. */
void ckpt_undo_commit(string_t world_dir);
bool ckpt_undo_capturing(void);
uint32_t ckpt_undo_captured(void); /* entries of the current/last pass */
/* X5: 32 KiB setvbuf write-buffer census: out[0] = granted, out[1] = fallback. */
void ckpt_undo_buf_stats(uint32_t out[2]);

typedef struct region_archive* (*ckpt_undo_region_fn)(void* ctx,
	enum world_dim dim, w_coord_t x, w_coord_t z);
typedef bool (*ckpt_undo_sync_fn)(void* ctx);
/* Put every before-image back through `region`, then `sync`, then remove the
 * journal. Restores only while `level_file` still has the header's crc.
 * 0 = no journal or a dead one (removed), 1 = restored and removed,
 * -1 = failed, journal kept (run it again). */
int ckpt_undo_restore(string_t world_dir, const char* level_file,
	ckpt_undo_region_fn region, ckpt_undo_sync_fn sync, void* ctx);
/* World load, before any region of the world is open: restore with own
 * region handles. false = refuse the load (journal kept). */
bool ckpt_undo_recover_on_load(string_t world_dir, const char* level_file);
/* Open a world's level.dat the way the world load does: level_archive_create, then undo an interrupted save
 * BEFORE the caller can rewrite level.dat -- a rewrite changes the crc the
 * journal is keyed on. false: nothing is open (the journal, if any, is kept);
 * *undo_refused says the open itself worked and the restore did not. The
 * level writer backs this up: it refuses to replace level.dat while a
 * journal exists (level_archive_undo_guard_bypass). */
bool ckpt_undo_level_open(struct level_archive* la, string_t world_dir,
						  bool* undo_refused);
#if defined(CAVEWII_SERVER_LOCAL_TEST) || defined(CAVEWII_REGION_ARCHIVE_TEST)
/* One-shot. 1: the journal cannot be opened (EIO). 2: a power cut during the
 * restore, after its first entry went back (journal kept, nothing synced). */
void ckpt_undo_test_fault(int kind);
/* Called by the restore after each entry went back (count so far), before
 * anything is synced or closed: where a test takes its power-cut image. */
void ckpt_undo_test_entry_hook(void (*hook)(uint32_t restored));
#endif

#endif
