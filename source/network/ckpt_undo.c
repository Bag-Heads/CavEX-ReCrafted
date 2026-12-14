/*
	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
// devkitPPC's newlib hides these POSIX declarations under -std=c99 -pedantic.
int fileno(FILE* f);
int fsync(int fd);
#endif

#include "../cNBT/buffer.h"
#include "ckpt_undo.h"
#include "level_archive.h"
#include "region_archive.h"
#ifdef PLATFORM_WII
#include "save_path.h"
#endif

#define UNDO_HEAD 16
#define UNDO_ENTRY_HEAD 28
#define UNDO_ENTRY_MAGIC 0x434B5545u /* "CKUE" */
/* A region record is at most 255 sectors of 4096 bytes. */
#define UNDO_RECORD_MAX (255u * 4096u)

/* A before-image belongs to one chunk of one dimension: the Overworld and
 * the Nether both have a chunk at every (x,z). */
struct undo_key {
	int32_t dim, x, z;
};
static struct {
	FILE* f;
	char* buf; /* pure-T1 32 KiB stdio write buffer; freed after fclose */
	bool active, dirty, broken, hooked;
	struct undo_key* keys;
	size_t count, cap;
} s_undo;

static void put_u32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}
static uint32_t get_u32(const uint8_t* p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
		| ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static bool undo_durable(FILE* f) {
	if(fflush(f) != 0)
		return false;
#ifdef _WIN32
	return _commit(_fileno(f)) == 0;
#else
	return fsync(fileno(f)) == 0;
#endif
}
static void undo_path(string_t out, string_t world_dir) {
	string_init_printf(out, "%s/%s", string_get_cstr(world_dir),
					   CKPT_UNDO_NAME);
#ifdef PLATFORM_WII
	save_path_set_parent(string_get_cstr(out));
#endif
}
#if defined(CAVEWII_SERVER_LOCAL_TEST) || defined(CAVEWII_REGION_ARCHIVE_TEST)
static int s_undo_test_fault;
void ckpt_undo_test_fault(int kind) { s_undo_test_fault = kind; }
static bool undo_test_fault_take(int kind) {
	if(s_undo_test_fault != kind)
		return false;
	s_undo_test_fault = 0;
	return true;
}
static void (*s_undo_test_entry_hook)(uint32_t restored);
void ckpt_undo_test_entry_hook(void (*hook)(uint32_t restored)) {
	s_undo_test_entry_hook = hook;
}
static void undo_test_entry(uint32_t restored) {
	if(s_undo_test_entry_hook)
		s_undo_test_entry_hook(restored);
}
#else
#define undo_test_fault_take(kind) false
#define undo_test_entry(restored) ((void)0)
#endif
/* Open for reading. Only ENOENT means "not there" (libdvm's FAT driver
 * reports a missing file as ENOENT and a card error as EIO); every other
 * failure is an error the caller must not read as absence. */
static FILE* undo_open_read(const char* path, bool* missing) {
	*missing = false;
	if(undo_test_fault_take(1)) {
		errno = EIO;
		return NULL;
	}
	errno = 0;
	FILE* f = fopen(path, "rb");
	if(!f)
		*missing = errno == ENOENT;
	return f;
}
/* Remove the journal; if the directory entry cannot go, empty the file so its
 * header can never validate again. */
static void undo_remove(const char* path) {
	if(remove(path) != 0 && errno != ENOENT) {
		FILE* f = fopen(path, "wb");
		if(f)
			fclose(f);
	}
}

bool ckpt_undo_file_crc(const char* path, uint32_t* crc, bool* missing) {
	*crc = 0;
	if(missing)
		*missing = false;
#ifdef PLATFORM_WII
	save_path_set_parent(path);
#endif
	errno = 0;
	FILE* f = fopen(path, "rb");
	if(!f) {
		if(missing)
			*missing = errno == ENOENT;
		return false;
	}
	uint8_t chunk[512];
	uint32_t sum = (uint32_t)crc32(0, NULL, 0);
	size_t n;
	while((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
		sum = (uint32_t)crc32(sum, chunk, (uInt)n);
	bool ok = !ferror(f);
	fclose(f);
	*crc = sum;
	return ok;
}

/* region_archive_commit_buffer, before anything is written for (x,z). */
static bool undo_before_write(struct region_archive* ra, w_coord_t x,
							  w_coord_t z) {
	if(!s_undo.active)
		return true;
	if(s_undo.broken || !s_undo.f)
		return false;
	struct undo_key key = {(int32_t)ra->dimension, (int32_t)x, (int32_t)z};
	for(size_t k = 0; k < s_undo.count; k++)
		if(s_undo.keys[k].dim == key.dim && s_undo.keys[k].x == key.x
		   && s_undo.keys[k].z == key.z)
			return true; /* the first image is the on-disk one: keep it */
	if(s_undo.count == s_undo.cap) {
		size_t cap = s_undo.cap ? s_undo.cap * 2 : 64;
		struct undo_key* keys = realloc(s_undo.keys, cap * sizeof(*keys));
		if(!keys)
			return false;
		s_undo.keys = keys;
		s_undo.cap = cap;
	}
	enum region_stored_kind kind = REGION_STORED_ABSENT;
	struct buffer record = BUFFER_INIT;
	if(!region_archive_read_stored(ra, x, z, &kind, &record))
		return false; /* transient: this chunk is not written this pass */
	uint8_t head[UNDO_ENTRY_HEAD];
	put_u32(head, UNDO_ENTRY_MAGIC);
	put_u32(head + 4, (uint32_t)ra->dimension);
	put_u32(head + 8, (uint32_t)x);
	put_u32(head + 12, (uint32_t)z);
	put_u32(head + 16, (uint32_t)kind);
	put_u32(head + 20, (uint32_t)record.len);
	uint32_t sum = (uint32_t)crc32(0, head, 24);
	if(record.len)
		sum = (uint32_t)crc32(sum, record.data, (uInt)record.len);
	put_u32(head + 24, sum);
	bool ok = record.len <= UNDO_RECORD_MAX
		&& fwrite(head, 1, sizeof(head), s_undo.f) == sizeof(head)
		&& (!record.len
			|| fwrite(record.data, 1, record.len, s_undo.f) == record.len);
	buffer_free(&record);
	if(!ok) {
		/* A half-appended entry would hide every later one from the scan. */
		s_undo.broken = true;
		return false;
	}
	s_undo.keys[s_undo.count++] = key;
	s_undo.dirty = true;
	return true;
}

/* Before a region header publication: I1. */
static bool undo_before_publish(void) {
	if(!s_undo.active || !s_undo.dirty)
		return true;
	if(s_undo.broken || !s_undo.f || !undo_durable(s_undo.f)) {
		s_undo.broken = true;
		return false;
	}
	s_undo.dirty = false;
	return true;
}

static uint32_t s_undo_buf_granted;
static uint32_t s_undo_buf_fallback;

bool ckpt_undo_capturing(void) { return s_undo.active; }
uint32_t ckpt_undo_captured(void) { return (uint32_t)s_undo.count; }
void ckpt_undo_buf_stats(uint32_t out[2]) {
	if(!out)
		return;
	out[0] = __atomic_load_n(&s_undo_buf_granted, __ATOMIC_RELAXED);
	out[1] = __atomic_load_n(&s_undo_buf_fallback, __ATOMIC_RELAXED);
}

void ckpt_undo_suspend(void) {
	s_undo.active = false;
	if(s_undo.hooked) {
		region_archive_undo_hooks(NULL, NULL);
		s_undo.hooked = false;
	}
	if(s_undo.f) {
		fclose(s_undo.f);
		s_undo.f = NULL;
	}
	free(s_undo.buf);
	s_undo.buf = NULL;
	free(s_undo.keys);
	s_undo.keys = NULL;
	s_undo.cap = 0;
	s_undo.dirty = false;
}

bool ckpt_undo_begin(string_t world_dir, uint32_t level_crc) {
	ckpt_undo_suspend();
	s_undo.count = 0;
	s_undo.broken = false;
	string_t path;
	undo_path(path, world_dir);
	uint8_t head[UNDO_HEAD];
	memcpy(head, "CVXUNDO1", 8);
	put_u32(head + 8, level_crc);
	put_u32(head + 12, (uint32_t)crc32(0, head, 12));
	FILE* f = fopen(string_get_cstr(path), "wb");
	char* buf = NULL;
	if(f) {
		buf = malloc(32768u);
		if(buf && setvbuf(f, buf, _IOFBF, 32768u) != 0) {
			free(buf);
			buf = NULL;
		}
		if(buf) {
			if(__atomic_add_fetch(&s_undo_buf_granted, 1u, __ATOMIC_RELAXED) == 1u)
				fprintf(stderr, "[ckpt_undo] 32 KiB write buffer granted\n");
		} else {
			uint32_t fb = __atomic_add_fetch(&s_undo_buf_fallback, 1u, __ATOMIC_RELAXED);
			fprintf(stderr, "[ckpt_undo] 32 KiB write buffer fallback #%u (default stdio)\n",
					(unsigned)fb);
		}
	}
	bool ok = f && fwrite(head, 1, sizeof(head), f) == sizeof(head)
		&& undo_durable(f);
	if(!ok) {
		if(f)
			fclose(f);
		free(buf);
		undo_remove(string_get_cstr(path));
		string_clear(path);
		return false;
	}
	string_clear(path);
	s_undo.f = f;
	s_undo.buf = buf;
	s_undo.active = true;
	region_archive_undo_hooks(undo_before_write, undo_before_publish);
	s_undo.hooked = true;
	return true;
}

void ckpt_undo_commit(string_t world_dir) {
	ckpt_undo_suspend();
	string_t path;
	undo_path(path, world_dir);
	undo_remove(string_get_cstr(path));
	string_clear(path);
}

enum undo_scan_result {
	UNDO_SCAN_OK = 0,
	UNDO_SCAN_CORRUPT = -1,
	UNDO_SCAN_IO_ERR = -2,
};

static bool undo_kind_len_valid(uint32_t kind, uint32_t len) {
	if(kind > (uint32_t)REGION_STORED_OPAQUE || len > UNDO_RECORD_MAX)
		return false;
	if(kind == (uint32_t)REGION_STORED_RAW)
		return len >= 6u;
	return len == 0u;
}

/* Validate the entire journal from offset UNDO_HEAD to EOF before replaying
 * any entry. Only clean EOF or a demonstrably incomplete final append (short
 * header with valid prefix or short payload at EOF) succeeds; bad magic,
 * invalid kind/length, or any complete entry with a bad CRC fails closed so
 * mid-file or ambiguous damage never triggers a partial rollback or removes
 * the journal. */
static enum undo_scan_result undo_validate_journal(FILE* f,
												   uint32_t* out_count) {
	static const uint8_t magic_bytes[4] = {'C', 'K', 'U', 'E'};
	uint8_t chunk[1024];
	uint32_t count = 0;
	for(;;) {
		uint8_t eh[UNDO_ENTRY_HEAD];
		size_t hn = fread(eh, 1, sizeof(eh), f);
		if(ferror(f))
			return UNDO_SCAN_IO_ERR;
		if(hn == 0) {
			*out_count = count;
			return UNDO_SCAN_OK;
		}
		if(hn < sizeof(eh)) {
			size_t mcheck = hn < 4u ? hn : 4u;
			if(memcmp(eh, magic_bytes, mcheck) != 0)
				return UNDO_SCAN_CORRUPT;
			if(hn >= 20u && get_u32(eh + 16) > (uint32_t)REGION_STORED_OPAQUE)
				return UNDO_SCAN_CORRUPT;
			if(hn >= 24u
			   && !undo_kind_len_valid(get_u32(eh + 16), get_u32(eh + 20)))
				return UNDO_SCAN_CORRUPT;
			*out_count = count;
			return UNDO_SCAN_OK; /* demonstrably incomplete final entry header */
		}
		if(get_u32(eh) != UNDO_ENTRY_MAGIC)
			return UNDO_SCAN_CORRUPT;
		uint32_t kind = get_u32(eh + 16), len = get_u32(eh + 20);
		if(!undo_kind_len_valid(kind, len))
			return UNDO_SCAN_CORRUPT;
		uint32_t sum = (uint32_t)crc32(0, eh, 24);
		uint32_t left = len;
		uint8_t first4[4];
		uint32_t first4_have = 0;
		bool raw_framed_checked = (kind != (uint32_t)REGION_STORED_RAW);
		while(left > 0) {
			size_t want = left < sizeof(chunk) ? left : sizeof(chunk);
			size_t got = fread(chunk, 1, want, f);
			if(ferror(f))
				return UNDO_SCAN_IO_ERR;
			if(got > 0) {
				if(!raw_framed_checked) {
					size_t take = 4u - first4_have;
					if(take > got)
						take = got;
					memcpy(first4 + first4_have, chunk, take);
					first4_have += (uint32_t)take;
					if(first4_have == 4u) {
						uint32_t framed_len = get_u32(first4);
						if(framed_len < 2u
						   || framed_len > UNDO_RECORD_MAX - 4u
						   || framed_len + 4u != len)
							return UNDO_SCAN_CORRUPT;
						raw_framed_checked = true;
					}
				}
				sum = (uint32_t)crc32(sum, chunk, (uInt)got);
				left -= (uint32_t)got;
			}
			if(got < want) {
				*out_count = count;
				return UNDO_SCAN_OK; /* demonstrably incomplete final payload */
			}
		}
		if(sum != get_u32(eh + 24))
			return UNDO_SCAN_CORRUPT;
		if(count == UINT32_MAX)
			return UNDO_SCAN_IO_ERR;
		count++;
	}
}

int ckpt_undo_restore(string_t world_dir, const char* level_file,
					  ckpt_undo_region_fn region, ckpt_undo_sync_fn sync,
					  void* ctx) {
	ckpt_undo_suspend();
	string_t path;
	undo_path(path, world_dir);
	bool absent = false;
	FILE* f = undo_open_read(string_get_cstr(path), &absent);
	if(!f) {
		if(!absent)
			fprintf(stderr, "[ckpt_undo] journal cannot be opened (errno %d): "
							"kept, nothing restored\n", errno);
		string_clear(path);
		return absent ? 0 : -1;
	}
	uint8_t head[UNDO_HEAD];
	/* The header was fsynced before the first capture, so a <=16-byte file
	 * whose header does not validate never had a published write behind it.
	 * Any bytes after an invalid 16-byte header are ambiguous corruption. */
	size_t hn = fread(head, 1, sizeof(head), f);
	if(ferror(f)) {
		fclose(f);
		string_clear(path);
		return -1;
	}
	bool alive = hn == sizeof(head)
		&& !memcmp(head, "CVXUNDO1", 8)
		&& get_u32(head + 12) == (uint32_t)crc32(0, head, 12);
	if(!alive && hn == sizeof(head)) {
		int extra = fgetc(f);
		if(ferror(f) || extra != EOF) {
			fprintf(stderr, "[ckpt_undo] corrupt header with trailing data: "
							"kept, nothing restored\n");
			fclose(f);
			string_clear(path);
			return -1;
		}
	}
	int rc = 0;
	if(alive) {
		uint32_t now = 0;
		bool missing = false;
		if(!ckpt_undo_file_crc(level_file, &now, &missing)) {
			/* level.dat unreadable right now: undecidable, keep everything. */
			fclose(f);
			string_clear(path);
			return -1;
		}
		alive = now == get_u32(head + 8);
	}
	uint32_t valid_count = 0;
	if(alive) {
		enum undo_scan_result scan = undo_validate_journal(f, &valid_count);
		if(scan != UNDO_SCAN_OK) {
			fprintf(stderr, "[ckpt_undo] journal validation failed (%s): "
							"kept, nothing restored\n",
					scan == UNDO_SCAN_CORRUPT ? "corrupt" : "io_error");
			fclose(f);
			string_clear(path);
			return -1;
		}
		if(fseek(f, UNDO_HEAD, SEEK_SET) != 0) {
			fclose(f);
			string_clear(path);
			return -1;
		}
	}
	uint32_t restored = 0;
	for(uint32_t idx = 0; alive && rc == 0 && idx < valid_count; idx++) {
		uint8_t eh[UNDO_ENTRY_HEAD];
		if(fread(eh, 1, sizeof(eh), f) != sizeof(eh)
		   || get_u32(eh) != UNDO_ENTRY_MAGIC) {
			rc = -1;
			break;
		}
		uint32_t kind = get_u32(eh + 16), len = get_u32(eh + 20);
		if(!undo_kind_len_valid(kind, len)) {
			rc = -1;
			break;
		}
		uint8_t* data = len ? malloc(len) : NULL;
		if(len && !data) {
			rc = -1;
			break;
		}
		if(len && fread(data, 1, len, f) != len) {
			free(data);
			rc = -1;
			break;
		}
		if(kind == (uint32_t)REGION_STORED_RAW) {
			uint32_t framed_len = get_u32(data);
			if(framed_len < 2u || framed_len > UNDO_RECORD_MAX - 4u
			   || framed_len + 4u != len) {
				free(data);
				rc = -1;
				break;
			}
		}
		uint32_t sum = (uint32_t)crc32(0, eh, 24);
		if(len)
			sum = (uint32_t)crc32(sum, data, (uInt)len);
		if(sum != get_u32(eh + 24)) {
			free(data);
			rc = -1;
			break;
		}
		enum world_dim dim = (enum world_dim)get_u32(eh + 4);
		w_coord_t x = (w_coord_t)(int32_t)get_u32(eh + 8);
		w_coord_t z = (w_coord_t)(int32_t)get_u32(eh + 12);
		struct region_archive* ra = region(ctx, dim, x, z);
		bool ok = ra != NULL;
		if(ok && kind == (uint32_t)REGION_STORED_RAW) {
			ok = len && region_archive_restore_stored(ra, x, z, data, len);
		} else if(ok && kind == (uint32_t)REGION_STORED_ABSENT) {
			ok = region_archive_remove_chunk(ra, x, z);
		} /* OPAQUE: the stored record was unreadable before; nothing to put back */
		free(data);
		if(!ok)
			rc = -1;
		else
			restored++;
		if(ok)
			undo_test_entry(restored);
		if(ok && undo_test_fault_take(2)) {
			fclose(f);
			string_clear(path);
			return -1; /* cut: no sync, the journal stays */
		}
	}
	if(ferror(f))
		rc = -1;
	fclose(f);
	if(rc == 0 && alive)
		rc = sync(ctx) ? 1 : -1;
	fprintf(stderr, "[ckpt_undo] %s entries=%u result=%d\n",
			alive ? "restore" : "dead journal removed", (unsigned)restored, rc);
	if(rc >= 0)
		undo_remove(string_get_cstr(path));
	string_clear(path);
	return rc;
}

/* World-load side: one own handle at a time, synced and closed on a switch. */
struct undo_cold {
	string_t world_dir;
	struct region_archive ra;
	bool open, failed;
};
static bool undo_cold_close(struct undo_cold* c) {
	if(!c->open)
		return true;
	c->open = false;
	bool ok = region_archive_sync(&c->ra);
	if(!region_archive_destroy(&c->ra))
		ok = false;
	if(!ok)
		c->failed = true;
	return ok;
}
static struct region_archive* undo_cold_region(void* ctx, enum world_dim dim,
											   w_coord_t x, w_coord_t z) {
	struct undo_cold* c = ctx;
	if(c->open && c->ra.dimension == dim && c->ra.x == CHUNK_REGION_COORD(x)
	   && c->ra.z == CHUNK_REGION_COORD(z))
		return &c->ra;
	if(!undo_cold_close(c))
		return NULL;
	if(!region_archive_create(&c->ra, c->world_dir, CHUNK_REGION_COORD(x),
							  CHUNK_REGION_COORD(z), dim))
		return NULL;
	c->open = true;
	return &c->ra;
}
static bool undo_cold_sync(void* ctx) {
	struct undo_cold* c = ctx;
	return undo_cold_close(c) && !c->failed;
}

bool ckpt_undo_recover_on_load(string_t world_dir, const char* level_file) {
	struct undo_cold cold;
	memset(&cold, 0, sizeof(cold));
	string_init_set(cold.world_dir, world_dir);
	/* The experimental deferred region IO has no index-entry removal; a
	 * world load has nothing in flight, so restore on the plain path. */
	bool deferred = region_archive_deferred_io_enabled();
	if(deferred)
		region_archive_deferred_io_enable(false);
	int rc = ckpt_undo_restore(world_dir, level_file, undo_cold_region,
							   undo_cold_sync, &cold);
	undo_cold_close(&cold);
	if(deferred)
		region_archive_deferred_io_enable(true);
	string_clear(cold.world_dir);
	return rc >= 0;
}

bool ckpt_undo_level_open(struct level_archive* la, string_t world_dir,
						  bool* undo_refused) {
	if(undo_refused)
		*undo_refused = false;
	if(!level_archive_create(la, world_dir))
		return false;
	if(ckpt_undo_recover_on_load(world_dir, string_get_cstr(la->file_name)))
		return true;
	if(undo_refused)
		*undo_refused = true;
	level_archive_discard(la);
	return false;
}
