/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* In-game Beta importer, part A1: worker thread, staging, manifest,
 * validation, atomic swap, power-cut recovery, selection hand-off.
 * Contract: beta_import.h; tmp/jobs/ingame-import-1030/CONTRACT.md.
 *
 * On-disk protocol (IMPORT-SAFE-SLIM, maintainer 2026-11-17 "never delete";
 * all inside texturepacks/, whose scanner hides dot folders, so the game
 * never lists a partial pack):
 *   1. RESOLVE ONCE, before anything is written: scan texturepacks/ to the
 *      end and stat every entry named "Beta-1.7.3" or "Beta 1.7.3" in any
 *      capitals. A read or stat error, two spellings of one name, or a file
 *      instead of a folder refuses the import. The exact path is recorded;
 *      the sound carry and the swap use only that record;
 *   2. build everything in a FRESH hidden folder (.beta-import-tmp, or
 *      .beta-import-tmp-N when that name is taken), write .cavewii-pack.json
 *      LAST (via a temp name + rename);
 *   3. swap: create the marker .beta-import-swap (magic line, transaction
 *      id, archive name, the old pack's exact spelling), rename the old pack
 *      to "Beta-1.7.3-old-N" (next free N; it is KEPT, the player deletes it
 *      by hand), rename the staging folder to "Beta-1.7.3", verify it, then
 *      remove the marker (only our own, checked by id);
 *   4. only then (main thread, poll) is the pack selected.
 * Nothing the player had is ever deleted. The only recursive delete is of
 * the staging folder THIS run created, and only while its rename to
 * "Beta-1.7.3" was never attempted. Folders found on the card (an older
 * version's .beta-import-tmp/-old/-legacy, the legacy "Beta 1.7.3") are left
 * alone: after a torn FAT rename two names can share one folder, so deleting
 * through either name could destroy a live pack.
 * A power cut leaves the previous pack under its own name, or in the archive
 * the marker names, or the complete new pack in place. bi_recover() (boot,
 * and before every import) renames the archive back when the marker says so
 * and the pack slot is empty; it never deletes a folder, and a recovery
 * error or a marker file that is not ours blocks the import.
 *
 * The folder is "Beta-1.7.3" (no space: the rig cannot stage spaced names
 * and the hardware path for them is unproven); the list shows the manifest
 * name "Beta 1.7.3" (texturepacks_display_name). */

#include "beta_import_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h> /* rmdir */

#include "thread.h"
#include "../util.h"

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define bi_mkdir(p) _mkdir(p)
#else
#define bi_mkdir(p) mkdir((p), 0777)
#endif

/* Below the server (63), region I/O (48) and mesher (32): the import only
 * uses time nobody else wants, so it can never starve the main thread or the
 * watchdog's feeders (libogc: higher number = higher priority). */
#define BI_THREAD_PRIORITY 16
#define BI_MANIFEST_MAX_FILES 8192 /* helper DEFAULT_LIMITS.files */

/* ---- sounds hook: coder B's beta_import_sound.c overrides this ---------- */

static bool s_sound_stub_ran;
static void (*s_asset_cleanup_hook)(void);

void bi_test_set_asset_cleanup_hook(void (*hook)(void)) {
	s_asset_cleanup_hook = hook;
}

__attribute__((weak)) int bi_sounds_import(const char* resources_dir,
										   const char* staging_dir,
										   bi_ctx* ctx) {
	(void)resources_dir;
	(void)staging_dir;
	(void)ctx;
	s_sound_stub_ran = true; /* "sounds: not yet" (B not linked) */
	return 0;
}

/* ---- small fs helpers ----------------------------------------------------- */

static bool fs_fail(const char* step, const char* from, const char* to,
					int error) {
	fprintf(stderr, "beta_import: %s '%s' -> '%s': errno=%d (%s)\n", step,
			from, to, error, strerror(error));
	errno = error;
	return false;
}

#ifdef _WIN32
/* A reader without FILE_SHARE_DELETE can briefly block a directory swap.
 * Ten total attempts, 50 ms apart; other errors still fail immediately. */
static bool win_fs_retry(unsigned* retries) {
	DWORD native_error = GetLastError();
	unsigned long dos_error = 0;
	_get_doserrno(&dos_error);
	if(*retries >= 9
	   || (errno != EACCES && native_error != ERROR_ACCESS_DENIED
		   && native_error != ERROR_SHARING_VIOLATION
		   && dos_error != ERROR_ACCESS_DENIED
		   && dos_error != ERROR_SHARING_VIOLATION))
		return false;
	++*retries;
	Sleep(50);
	return true;
}

static void win_fs_retry_log(const char* step, const char* path,
							 unsigned retries) {
	if(!retries)
		return;
	int error = errno;
	unsigned long dos_error = 0;
	_get_doserrno(&dos_error);
	fprintf(stderr, "beta_import: %s '%s': retries=%u\n", step, path,
			retries);
	errno = error;
	_set_doserrno(dos_error);
}

static int win_delete_retry(const char* path, bool directory) {
	unsigned retries = 0;
	int result;
	do {
		result = directory ? rmdir(path) : remove(path);
	} while(result != 0 && win_fs_retry(&retries));
	win_fs_retry_log(directory ? "rmtree.rmdir" : "rmtree.remove", path,
					 retries);
	return result;
}
#define bi_remove(p) win_delete_retry((p), false)
#define bi_rmdir(p) win_delete_retry((p), true)
#else
#define bi_remove(p) remove(p)
#define bi_rmdir(p) rmdir(p)
#endif

static bool rename_logged(const char* step, const char* from, const char* to) {
#ifdef _WIN32
	unsigned retries = 0;
	int result;
	do {
		result = rename(from, to);
	} while(result != 0 && win_fs_retry(&retries));
	win_fs_retry_log(step, from, retries);
	if(result == 0)
#else
	if(rename(from, to) == 0)
#endif
		return true;
	int error = errno;
#ifdef _WIN32
	unsigned long native_error = 0;
	_get_doserrno(&native_error);
	fprintf(stderr,
			"beta_import: %s '%s' -> '%s': errno=%d (%s), winerror=%lu\n",
			step, from, to, error, strerror(error), native_error);
	errno = error;
	return false;
#else
	return fs_fail(step, from, to, error);
#endif
}

/* 1 = exists (st filled), 0 = absent, -1 = any other error (fail closed). */
static int stat3(const char* path, struct stat* st) {
	errno = 0;
	if(stat(path, st) == 0)
		return 1;
	return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
}

static bool is_dir(const char* path) {
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_file(const char* path) {
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool join(char* out, size_t len, const char* a, const char* b) {
	int n = snprintf(out, len, "%s/%s", a, b);
	return n >= 0 && (size_t)n < len;
}


bool bi_mkdirs(const char* path) {
	char buf[BI_PATH_MAX];
	if(snprintf(buf, sizeof(buf), "%s", path) >= (int)sizeof(buf))
		return false;
	for(char* p = buf + 1; *p; p++) {
		if(*p != '/')
			continue;
		if(p[-1] == ':') /* "sd:/" device root */
			continue;
		*p = '\0';
		if(!is_dir(buf))
			bi_mkdir(buf);
		*p = '/';
	}
	if(!is_dir(buf))
		bi_mkdir(buf);
	return is_dir(buf);
}

bool bi_rmtree(const char* path) {
	if(!is_dir(path)) {
		if(bi_remove(path) == 0)
			return true;
		int error = errno;
		return !is_file(path) || fs_fail("rmtree.remove", path, path, error);
	}
	DIR* d = opendir(path);
	if(!d)
		return fs_fail("rmtree.opendir", path, path, errno);
	bool ok = true;
	int error = 0;
	struct dirent* e;
	while((e = readdir(d))) {
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char child[BI_PATH_MAX];
		if(!join(child, sizeof(child), path, e->d_name)) {
			ok = fs_fail("rmtree.join", path, e->d_name, ENAMETOOLONG);
			if(!error)
				error = errno;
			continue;
		}
		if(is_dir(child)) {
			if(!bi_rmtree(child)) {
				ok = false;
				if(!error)
					error = errno;
			}
		} else if(bi_remove(child) != 0) {
			ok = fs_fail("rmtree.remove", path, child, errno);
			if(!error)
				error = errno;
		}
	}
	closedir(d);
	if(bi_rmdir(path) != 0)
		return fs_fail("rmtree.rmdir", path, path, errno);
	return ok || fs_fail("rmtree", path, path, error);
}

/* ---- SHA-256 (FIPS 180-4) -------------------------------------------------- */

static const uint32_t K256[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
	0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
	0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
	0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
	0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
	0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
	0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
	0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
	0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(bi_sha256* s, const uint8_t* p) {
	uint32_t w[64];
	for(int i = 0; i < 16; i++)
		w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16)
			| ((uint32_t)p[4 * i + 2] << 8) | p[4 * i + 3];
	for(int i = 16; i < 64; i++) {
		uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
		uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4],
			 f = s->h[5], g = s->h[6], h = s->h[7];
	for(int i = 0; i < 64; i++) {
		uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25))
			+ ((e & f) ^ (~e & g)) + K256[i] + w[i];
		uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22))
			+ ((a & b) ^ (a & c) ^ (b & c));
		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}
	s->h[0] += a;
	s->h[1] += b;
	s->h[2] += c;
	s->h[3] += d;
	s->h[4] += e;
	s->h[5] += f;
	s->h[6] += g;
	s->h[7] += h;
}

void bi_sha256_init(bi_sha256* s) {
	static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372,
								   0xa54ff53a, 0x510e527f, 0x9b05688c,
								   0x1f83d9ab, 0x5be0cd19};
	memcpy(s->h, iv, sizeof(iv));
	s->len = 0;
	s->fill = 0;
}

void bi_sha256_update(bi_sha256* s, const void* data, size_t n) {
	const uint8_t* p = data;
	s->len += n;
	while(n) {
		size_t take = 64 - s->fill < n ? 64 - s->fill : n;
		memcpy(s->buf + s->fill, p, take);
		s->fill += take;
		p += take;
		n -= take;
		if(s->fill == 64) {
			sha256_block(s, s->buf);
			s->fill = 0;
		}
	}
}

void bi_sha256_final(bi_sha256* s, uint8_t out[32]) {
	uint64_t bits = s->len * 8;
	uint8_t pad = 0x80;
	bi_sha256_update(s, &pad, 1);
	pad = 0;
	while(s->fill != 56)
		bi_sha256_update(s, &pad, 1);
	uint8_t lenb[8];
	for(int i = 0; i < 8; i++)
		lenb[i] = (uint8_t)(bits >> (56 - 8 * i));
	bi_sha256_update(s, lenb, 8);
	for(int i = 0; i < 8; i++) {
		out[4 * i] = (uint8_t)(s->h[i] >> 24);
		out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
		out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
		out[4 * i + 3] = (uint8_t)s->h[i];
	}
}

/* ---- progress (shared with the main thread) ------------------------------- */

static void ctx_lock(bi_ctx* ctx) {
	if(ctx->lock)
		thread_mutex_lock(ctx->lock);
}
static void ctx_unlock(bi_ctx* ctx) {
	if(ctx->lock)
		thread_mutex_unlock(ctx->lock);
}

void bi_progress_set(bi_ctx* ctx, bi_state state, int done, int total,
					 const char* msg) {
	ctx_lock(ctx);
	ctx->p.state = state;
	ctx->p.done = done;
	ctx->p.total = total;
	if(msg)
		snprintf(ctx->p.msg, sizeof(ctx->p.msg), "%s", msg);
	ctx_unlock(ctx);
}

void bi_progress_step(bi_ctx* ctx, int done) {
	ctx_lock(ctx);
	ctx->p.done = done;
	ctx_unlock(ctx);
}

void bi_progress_sound_skipped(bi_ctx* ctx) {
	ctx_lock(ctx);
	ctx->p.sounds_skipped_memory++;
	ctx_unlock(ctx);
}

void bi_cancel_set(bi_ctx* ctx) {
	if(ctx)
		__atomic_store_n(&ctx->cancel, true, __ATOMIC_RELEASE);
}

bool bi_cancel_requested(bi_ctx* ctx) {
	return ctx && __atomic_load_n(&ctx->cancel, __ATOMIC_ACQUIRE);
}

/* ---- paths, jar discovery ---------------------------------------------- */

void bi_default_paths_for(bool wii, struct bi_paths* out) {
	memset(out, 0, sizeof(*out));
	if(wii) {
		/* Fixed inputs fit the caller-owned BI_PATH_MAX buffers. */
		path_from_root("beta", out->beta_dir, sizeof(out->beta_dir));
		path_from_root("beta/resources", out->resources_dir,
					   sizeof(out->resources_dir));
		path_from_root("texturepacks", out->packs_dir, sizeof(out->packs_dir));
		snprintf(out->assets_dir, sizeof(out->assets_dir), "%s",
				 storage_file(STORAGE_ASSETS));
	} else {
		snprintf(out->beta_dir, sizeof(out->beta_dir), "beta");
		snprintf(out->resources_dir, sizeof(out->resources_dir),
				 "beta/resources");
		snprintf(out->packs_dir, sizeof(out->packs_dir), "texturepacks");
		snprintf(out->assets_dir, sizeof(out->assets_dir), "assets");
	}
}

void bi_default_paths(struct bi_paths* out) {
#ifdef PLATFORM_WII
	bi_default_paths_for(true, out);
#else
	bi_default_paths_for(false, out);
#endif
}

static bool ends_with_jar(const char* name) {
	size_t n = strlen(name);
	if(n < 5)
		return false;
	const char* x = name + n - 4;
	return x[0] == '.' && (x[1] | 32) == 'j' && (x[2] | 32) == 'a'
		&& (x[3] | 32) == 'r';
}

bool bi_jar_is_beta(const char* path);

/* Fixed roots only; no card crawl. At most five path components below home.
 * Whole-folder copies win ties; the old beta/ layout remains supported. */
static void source_roots(const struct bi_paths* paths, char roots[3][BI_PATH_MAX]) {
	snprintf(roots[0], BI_PATH_MAX, "%s/.minecraft", paths->beta_dir);
	char home[BI_PATH_MAX];
	snprintf(home, sizeof(home), "%s", paths->beta_dir);
	char* slash = strrchr(home, '/');
	if(slash) *slash = 0;
	else snprintf(home, sizeof(home), ".");
	snprintf(roots[1], BI_PATH_MAX, "%s/.minecraft", home);
	snprintf(roots[2], BI_PATH_MAX, "%s", paths->beta_dir);
}

bool bi_find_jar(const struct bi_paths* paths, char* out, size_t out_len) {
	char roots[3][BI_PATH_MAX], invalid[BI_PATH_MAX] = "";
	source_roots(paths, roots);
	char preferred[BI_PATH_MAX];
	const char* const names[] = {"versions/b1.7.3/b1.7.3.jar", "b1.7.3.jar", "bin/minecraft.jar"};
	for(size_t n = 0; n < 3; n++)
		for(size_t r = 0; r < 3; r++)
			if(join(preferred, sizeof(preferred), roots[r], names[n]) && is_file(preferred)) {
				if(bi_jar_is_beta(preferred))
					return snprintf(out, out_len, "%s", preferred) < (int)out_len;
				if(!invalid[0]) snprintf(invalid, sizeof(invalid), "%s", preferred);
			}
	DIR* d = opendir(paths->beta_dir);
	if(!d) {
		if(invalid[0]) return snprintf(out, out_len, "%s", invalid) < (int)out_len;
		return false;
	}
	char best[256] = "", fallback[256] = "";
	struct dirent* e;
	unsigned entries = 0;
	while((e = readdir(d))) {
		/* Refuse the entire fallback scan at the cap: never choose a
		 * readdir-order-dependent subset. Exact paths above still work. */
		if(++entries > 256) {
			closedir(d);
			if(invalid[0]) return snprintf(out, out_len, "%s", invalid) < (int)out_len;
			errno = E2BIG;
			return false;
		}
		if(e->d_name[0] == '.' || !ends_with_jar(e->d_name)
		   || strlen(e->d_name) >= sizeof(best))
			continue;
		char full[BI_PATH_MAX];
		if(!join(full, sizeof(full), paths->beta_dir, e->d_name)
		   || !is_file(full))
			continue;
		if(!fallback[0] || strcmp(e->d_name, fallback) < 0)
			memcpy(fallback, e->d_name, strlen(e->d_name) + 1);
		if(bi_jar_is_beta(full) && (!best[0] || strcmp(e->d_name, best) < 0))
			memcpy(best, e->d_name, strlen(e->d_name) + 1);
	}
	closedir(d);
	if(!best[0] && invalid[0])
		return snprintf(out, out_len, "%s", invalid) < (int)out_len;
	/* Keep an invalid jar discoverable so Import can explain the refusal. */
	if(!best[0]) memcpy(best, fallback, sizeof(best));
	if(!best[0])
		return false;
	int n = snprintf(out, out_len, "%s/%s", paths->beta_dir, best);
	return n >= 0 && (size_t)n < out_len;
}

/* ---- manifest (helper core._prepare's .cavewii-pack.json) ------------------ */

#include "beta_import_assets.inc"

struct file_list {
	char** rel;
	size_t count, cap;
};

static bool list_files(const char* root, const char* rel, struct file_list* fl) {
	char dir[BI_PATH_MAX];
	if(rel[0] ? !join(dir, sizeof(dir), root, rel)
			  : snprintf(dir, sizeof(dir), "%s", root) >= (int)sizeof(dir))
		return false;
	DIR* d = opendir(dir);
	if(!d)
		return false;
	bool ok = true;
	while(ok) {
		errno = 0;
		struct dirent* e = readdir(d);
		if(!e) {
			if(errno) /* a read error is never the end of the folder */
				ok = fs_fail("manifest.readdir", dir, rel, errno);
			break;
		}
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char sub[BI_PATH_MAX], full[BI_PATH_MAX];
		if(rel[0] ? !join(sub, sizeof(sub), rel, e->d_name)
				  : snprintf(sub, sizeof(sub), "%s", e->d_name)
					  >= (int)sizeof(sub)) {
			ok = false;
			break;
		}
		if(!join(full, sizeof(full), root, sub)) {
			ok = false;
			break;
		}
		/* A listed entry that cannot be stat'ed, or is neither a file nor a
		 * folder, is an error: never hashed as a file, never skipped. */
		struct stat st;
		if(stat3(full, &st) != 1) {
			ok = fs_fail("manifest.stat", full, sub, errno ? errno : ENOENT);
			break;
		}
		if(S_ISDIR(st.st_mode)) {
			ok = list_files(root, sub, fl);
			continue;
		}
		if(!S_ISREG(st.st_mode)) {
			ok = fs_fail("manifest.type", full, sub, EINVAL);
			break;
		}
		if(!rel[0] && (!strcmp(sub, BI_MANIFEST)
					   || !strcmp(sub, BI_MANIFEST ".tmp")))
			continue;
		if(fl->count >= BI_MANIFEST_MAX_FILES) {
			ok = false;
			break;
		}
		if(fl->count == fl->cap) {
			size_t cap = fl->cap ? fl->cap * 2 : 128;
			char** grown = realloc(fl->rel, cap * sizeof(char*));
			if(!grown) {
				ok = false;
				break;
			}
			fl->rel = grown;
			fl->cap = cap;
		}
		size_t len = strlen(sub) + 1;
		fl->rel[fl->count] = malloc(len);
		if(!fl->rel[fl->count]) {
			ok = false;
			break;
		}
		memcpy(fl->rel[fl->count++], sub, len);
	}
	closedir(d);
	return ok;
}

static void free_list(struct file_list* fl) {
	for(size_t i = 0; i < fl->count; i++)
		free(fl->rel[i]);
	free(fl->rel);
	memset(fl, 0, sizeof(*fl));
}

static int cmp_str(const void* a, const void* b) {
	return strcmp(*(char* const*)a, *(char* const*)b);
}

static bool hash_file(const char* path, char hex[65], long* size,
					  uint8_t* buf, size_t buf_len) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	bi_sha256 s;
	bi_sha256_init(&s);
	long total = 0;
	size_t n;
	while((n = fread(buf, 1, buf_len, f)) > 0) {
		bi_sha256_update(&s, buf, n);
		total += (long)n;
	}
	bool ok = !ferror(f);
	fclose(f);
	uint8_t d[32];
	bi_sha256_final(&s, d);
	for(int i = 0; i < 32; i++)
		snprintf(hex + 2 * i, 3, "%02x", d[i]);
	*size = total;
	return ok;
}

/* JSON string body for a path we wrote ourselves (ASCII, no quotes or
 * backslashes in any pack path; anything else is refused). */
static bool json_safe(const char* s) {
	for(; *s; s++)
		if((unsigned char)*s < 0x20 || (unsigned char)*s >= 0x7f || *s == '"'
		   || *s == '\\')
			return false;
	return true;
}

/* Hashes every staged file (this is also the read-back check: every byte
 * the pack will be loaded from is read once more from the card) and writes
 * the manifest in json.dumps(indent=2, sort_keys=True) form. */
static bool write_manifest(const char* staging, const char* jar_stem,
						   bi_ctx* ctx) {
	struct file_list fl = {0};
	if(!list_files(staging, "", &fl)) {
		free_list(&fl);
		return false;
	}
	qsort(fl.rel, fl.count, sizeof(char*), cmp_str);
	char tmp[BI_PATH_MAX], final_path[BI_PATH_MAX];
	if(!join(tmp, sizeof(tmp), staging, BI_MANIFEST ".tmp")
	   || !join(final_path, sizeof(final_path), staging, BI_MANIFEST)) {
		free_list(&fl);
		return false;
	}
	uint8_t* buf = malloc(16384);
	FILE* f = buf ? fopen(tmp, "wb") : NULL;
	bool ok = f != NULL && json_safe(jar_stem);
	if(ok)
		fprintf(f, "{\n  \"files\": [\n");
	for(size_t i = 0; ok && i < fl.count; i++) {
		if(bi_cancel_requested(ctx)) {
			ok = false;
			break;
		}
		char full[BI_PATH_MAX], hex[65];
		long size = 0;
		ok = json_safe(fl.rel[i]) && join(full, sizeof(full), staging, fl.rel[i])
			&& hash_file(full, hex, &size, buf, 16384);
		if(ok)
			fprintf(f,
					"    {\n      \"path\": \"%s\",\n      \"sha256\": \"%s\",\n"
					"      \"size\": %ld\n    }%s\n",
					fl.rel[i], hex, size, i + 1 < fl.count ? "," : "");
		bi_progress_step(ctx, (int)i + 1);
	}
	if(ok)
		fprintf(f,
				"  ],\n  \"look\": \"crisp\",\n  \"name\": \"%s\",\n"
				"  \"schema_version\": 1,\n  \"source\": {\n"
				"    \"kind\": \"zip\",\n    \"name\": \"%s\"\n  }\n}\n",
				BI_PACK_DISPLAY, jar_stem);
	if(f && fclose(f) != 0)
		ok = false;
	free(buf);
	free_list(&fl);
	if(ok) {
		remove(final_path);
		ok = rename(tmp, final_path) == 0;
	}
	if(!ok)
		remove(tmp);
	return ok;
}

/* Every file the helper writes for a client jar is present and non-empty. */
static bool validate_staging(const char* staging, char* why, size_t why_len) {
	static const char* const extra[] = {"gui_2.png", "anim.png", "pointer.png"};
	for(size_t i = 0; i < BI_TEXTURE_COUNT + 3; i++) {
		const char* rel = i < BI_TEXTURE_COUNT ? bi_textures[i].dest
											   : extra[i - BI_TEXTURE_COUNT];
		char full[BI_PATH_MAX];
		struct stat st;
		if(!join(full, sizeof(full), staging, rel) || stat(full, &st) != 0
		   || !S_ISREG(st.st_mode) || st.st_size <= 0) {
			snprintf(why, why_len, "%s", rel);
			return false;
		}
	}
	return true;
}

/* ---- resolve once, swap, recovery (IMPORT-SAFE-SLIM) --------------------- */

static bool crash_here(bi_ctx* ctx, int step) {
	return ctx && ctx->crash_after_step == step;
}

static bool name_eq_ci(const char* a, const char* b) {
	for(; *a && *b; a++, b++)
		if(tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return false;
	return !*a && !*b;
}

static bool carry_fail(bi_ctx* ctx, const char* what, const char* path) {
	int error = errno;
	char msg[128];
	snprintf(msg, sizeof(msg),
			 "Can't keep your existing Beta sounds (%s). Nothing was changed.",
			 what);
	fprintf(stderr, "[beta_import] keep sounds: %s: %s (errno %d)\n", what,
			path, error);
	bi_progress_set(ctx, BI_FAILED, 0, 0, msg);
	return false;
}

/* A refusal before anything the player had was renamed. */
static bool safe_fail(bi_ctx* ctx, const char* what, const char* path) {
	int error = errno;
	char msg[128];
	snprintf(msg, sizeof(msg),
			 "Can't replace your Beta pack safely (%s). Nothing was changed.",
			 what);
	fprintf(stderr, "[beta_import] safe swap: %s: %s (errno %d)\n", what, path,
			error);
	bi_progress_set(ctx, BI_FAILED, 0, 0, msg);
	return false;
}

/* The ONE lookup of the previous pack. FAT (the card) and NTFS ignore case,
 * so an older helper's "beta-1.7.3" IS the "Beta-1.7.3" folder there; the
 * scan makes PC/Linux behave the same. The folder is read to the end; every
 * entry with either name is stat'ed. Any readdir error, a stat error on a
 * match (a listed entry that stats "absent" included), a second spelling of
 * a name, or a match that is not a folder fails closed. */
bool bi_resolve_packs(const struct bi_paths* paths, bi_ctx* ctx,
					  struct bi_resolved* out) {
	memset(out, 0, sizeof(*out));
	DIR* d = opendir(paths->packs_dir);
	if(!d)
		return carry_fail(ctx, "can't look for the old pack", paths->packs_dir);
	bool ok = true;
	while(ok) {
		errno = 0;
		struct dirent* e = readdir(d);
		if(!e) {
			if(errno) /* a read error is never the end of the folder */
				ok = carry_fail(ctx, "can't look for the old pack",
								paths->packs_dir);
			break;
		}
		bool pack = name_eq_ci(e->d_name, BI_PACK_NAME);
		if(!pack && !name_eq_ci(e->d_name, BI_LEGACY_NAME))
			continue;
		char* path = pack ? out->pack : out->legacy;
		bool* has = pack ? &out->has_pack : &out->has_legacy;
		/* EVERY match is stat'ed, also one after a valid match. */
		char found[BI_PATH_MAX];
		struct stat st;
		if(!join(found, sizeof(found), paths->packs_dir, e->d_name)) {
			errno = ENAMETOOLONG;
			ok = carry_fail(ctx, "path too long", paths->packs_dir);
		} else if(stat3(found, &st) != 1) {
			ok = carry_fail(ctx, "can't look for the old pack", found);
		} else if(*has) {
			errno = EEXIST;
			ok = safe_fail(ctx,
						   pack ? "two Beta-1.7.3 folders differ only in capitals"
								: "two \"Beta 1.7.3\" folders differ only in capitals",
						   found);
		} else if(!S_ISDIR(st.st_mode)) {
			errno = ENOTDIR;
			ok = safe_fail(ctx,
						   pack ? "Beta-1.7.3 is a file, not a folder"
								: "\"Beta 1.7.3\" is a file, not a folder",
						   found);
		} else {
			memcpy(path, found, sizeof(found));
			*has = true;
		}
	}
	closedir(d);
	if(!ok)
		memset(out, 0, sizeof(*out));
	return ok;
}

/* First "<dir>/<stem>-<N>" (N = from..BI_FRESH_MAX; N == 0 is the bare stem)
 * that nothing exists under. 1 = found, 0 = all taken, -1 = a stat error
 * (never read as "free"). */
static int fresh_name(char* out, size_t len, const char* dir, const char* stem,
					  int from) {
	for(int i = from; i <= BI_FRESH_MAX; i++) {
		int n = i ? snprintf(out, len, "%s/%s-%d", dir, stem, i)
				  : snprintf(out, len, "%s/%s", dir, stem);
		if(n < 0 || (size_t)n >= len) {
			errno = ENAMETOOLONG;
			return -1;
		}
		struct stat st;
		int there = stat3(out, &st);
		if(there <= 0)
			return there < 0 ? -1 : 1;
	}
	errno = EEXIST;
	return 0;
}

/* The marker. Four lines, written whole BEFORE the first rename:
 *   CavEX-import-swap 1 / id=<16 hex> / archive=<name> / original=<name>
 * The magic line, the transaction id and the final newline are the proof that
 * the file is this importer's and complete. A file at the marker path that
 * does not parse is NOT ours: it is never truncated, rewritten or removed,
 * and it blocks the import. Our own marker is removed only by content: the
 * id read back must be the id the caller acted on. */
#define BI_MARKER_MAGIC "CavEX-import-swap 1"
#define BI_MARKER_FIELD 64
#define BI_MARKER_ID 17 /* 16 hex digits + NUL */

static bool marker_line(const char** at, const char* key, char* out,
						size_t out_len) {
	size_t key_len = strlen(key);
	if(strncmp(*at, key, key_len))
		return false;
	const char* value = *at + key_len;
	const char* end = strchr(value, '\n');
	if(!end || end == value || (size_t)(end - value) >= out_len)
		return false;
	memcpy(out, value, (size_t)(end - value));
	out[end - value] = '\0';
	*at = end + 1;
	return true;
}

static bool marker_read(const char* marker, char id[BI_MARKER_ID],
						char archive[BI_MARKER_FIELD],
						char original[BI_MARKER_FIELD]) {
	FILE* f = fopen(marker, "rb");
	if(!f)
		return false;
	char buf[2 * BI_MARKER_FIELD + 96];
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	bool ok = !ferror(f);
	fclose(f);
	buf[n] = '\0';
	const char* at = buf;
	if(!ok || strlen(buf) != n
	   || strncmp(at, BI_MARKER_MAGIC "\n", sizeof(BI_MARKER_MAGIC)))
		return false;
	at += sizeof(BI_MARKER_MAGIC); /* magic + its newline */
	if(!marker_line(&at, "id=", id, BI_MARKER_ID)
	   || !marker_line(&at, "archive=", archive, BI_MARKER_FIELD)
	   || !marker_line(&at, "original=", original, BI_MARKER_FIELD) || *at)
		return false;
	if(strlen(id) != BI_MARKER_ID - 1)
		return false;
	for(const char* c = id; *c; c++)
		if(!isxdigit((unsigned char)*c))
			return false;
	/* Only names this importer writes: "Beta-1.7.3-old-<digits>" and a
	 * spelling of "Beta-1.7.3". Never a path. */
	size_t prefix = strlen(BI_ARCHIVE_STEM "-");
	if(strncmp(archive, BI_ARCHIVE_STEM "-", prefix) || !archive[prefix])
		return false;
	for(const char* c = archive + prefix; *c; c++)
		if(*c < '0' || *c > '9')
			return false;
	return name_eq_ci(original, BI_PACK_NAME);
}

/* Creates the marker; never opens an existing file (O_EXCL). */
static bool marker_write(const char* marker, const char* id,
						 const char* archive, const char* original) {
#ifndef O_BINARY
#define O_BINARY 0
#endif
	int fd = open(marker, O_WRONLY | O_CREAT | O_EXCL | O_BINARY, 0666);
	if(fd < 0)
		return false;
	char text[2 * BI_MARKER_FIELD + 96];
	int n = snprintf(text, sizeof(text),
					 BI_MARKER_MAGIC "\nid=%s\narchive=%s\noriginal=%s\n", id,
					 archive, original);
	bool ok = n > 0 && (size_t)n < sizeof(text)
		&& write(fd, text, (size_t)n) == (ssize_t)n;
	int error = ok ? 0 : (errno ? errno : EIO);
	if(close(fd) != 0 && ok) {
		ok = false;
		error = errno;
	}
	if(!ok) {
		remove(marker); /* this call created it */
		errno = error;
	}
	return ok;
}

/* Removes the marker only when its content is ours AND carries `id`. */
static bool marker_remove_own(const char* marker, const char* id) {
	char now[BI_MARKER_ID], archive[BI_MARKER_FIELD], original[BI_MARKER_FIELD];
	if(!marker_read(marker, now, archive, original) || strcmp(now, id)) {
		fprintf(stderr, "beta_import: marker '%s' is not the one this step "
						"wrote: left alone\n", marker);
		return false;
	}
	return remove(marker) == 0 || fs_fail("marker.remove", marker, marker, errno);
}

static void marker_new_id(char id[BI_MARKER_ID]) {
	static unsigned counter;
	unsigned long a = (unsigned long)time(NULL);
	unsigned long b = (unsigned long)clock() ^ (++counter * 2654435761u)
		^ (unsigned long)(uintptr_t)id;
	snprintf(id, BI_MARKER_ID, "%08lx%08lx", a & 0xfffffffful, b & 0xfffffffful);
}

static bool is_dir3(const char* path) { /* provably a folder right now */
	struct stat st;
	return stat3(path, &st) == 1 && S_ISDIR(st.st_mode);
}

static void set_archived(bi_ctx* ctx, const char* name) {
	ctx_lock(ctx);
	snprintf(ctx->p.archived, sizeof(ctx->p.archived), "%s", name);
	ctx_unlock(ctx);
}

bool bi_swap_into_place(const struct bi_paths* paths, const char* staging,
						const struct bi_resolved* r, bi_ctx* ctx) {
	char target[BI_PATH_MAX], archive[BI_PATH_MAX], marker[BI_PATH_MAX];
	char id[BI_MARKER_ID], was[BI_MARKER_ID], f1[BI_MARKER_FIELD],
		f2[BI_MARKER_FIELD];
	struct stat st;
	if(!join(target, sizeof(target), paths->packs_dir, BI_PACK_NAME)
	   || !join(marker, sizeof(marker), paths->packs_dir, BI_MARKER_NAME)) {
		errno = ENAMETOOLONG;
		return safe_fail(ctx, "path too long", paths->packs_dir);
	}
	/* A file at the marker path: only OUR marker of a SETTLED earlier swap
	 * (the pack slot is occupied, nothing is left to restore) may go. */
	int have = stat3(marker, &st);
	if(have < 0)
		return safe_fail(ctx, "can't check for an interrupted import", marker);
	if(have == 1) {
		if(!S_ISREG(st.st_mode) || !marker_read(marker, was, f1, f2))
			return safe_fail(ctx, "an unknown .beta-import-swap file is in the way",
							 marker);
		if(!r->has_pack)
			return safe_fail(ctx, "an interrupted import is not repaired yet",
							 marker);
		if(!marker_remove_own(marker, was))
			return safe_fail(ctx, "can't write to the card", marker);
	}
	if(r->has_pack) {
		/* Still the folder that was resolved (and carried from)? An error
		 * here is never "no old pack": no other entry is looked for. */
		if(!is_dir3(r->pack))
			return safe_fail(ctx, "can't check the old pack again", r->pack);
		int got = fresh_name(archive, sizeof(archive), paths->packs_dir,
							 BI_ARCHIVE_STEM, 1);
		if(got < 0)
			return safe_fail(ctx, "can't pick a name for the old pack", archive);
		if(got == 0)
			return safe_fail(ctx, "delete some Beta-1.7.3-old-N folders first",
							 paths->packs_dir);
		const char* archive_name = strrchr(archive, '/') + 1;
		marker_new_id(id);
		if(!marker_write(marker, id, archive_name, strrchr(r->pack, '/') + 1))
			return safe_fail(ctx, "can't write to the card", marker);
		if(crash_here(ctx, 1))
			return true; /* power cut: marker written, nothing renamed */
		if(!rename_logged("swap.archive", r->pack, archive)) {
			int error = errno;
			if(is_dir3(r->pack)) /* provably not moved: our marker can go */
				marker_remove_own(marker, id);
			errno = error;
			return safe_fail(ctx, "can't move the old pack aside", r->pack);
		}
		set_archived(ctx, archive_name);
		fprintf(stderr, "[beta_import] previous pack kept as %s\n", archive);
		if(crash_here(ctx, 2))
			return true; /* power cut: old pack archived, slot empty */
	} else if(stat3(target, &st) != 0) {
		/* Nothing was listed under this name, yet something answers to it. */
		return safe_fail(ctx, "the Beta-1.7.3 name is taken or unreadable",
						 target);
	}
	ctx->publish_attempted = true; /* staging is never deleted from here on */
	if(!rename_logged("swap.install", staging, target)) {
		if(r->has_pack && rename_logged("swap.rollback", archive, r->pack)
		   && is_dir3(r->pack)) {
			marker_remove_own(marker, id); /* the old pack is verified back */
			set_archived(ctx, "");
		}
		/* else: the marker stays; bi_recover renames the archive back. */
		return false;
	}
	if(crash_here(ctx, 3))
		return true; /* power cut: new pack in place, marker still there */
	if(r->has_pack && is_dir3(target))
		marker_remove_own(marker, id); /* the slot verifiably holds a pack */
	return true;
}

/* Entries named like the pack (any capitals, any type). -1 = scan error. */
static int count_pack_names(const char* packs_dir) {
	DIR* d = opendir(packs_dir);
	if(!d)
		return -1;
	int count = 0;
	for(;;) {
		errno = 0;
		struct dirent* e = readdir(d);
		if(!e) {
			if(errno)
				count = -1;
			break;
		}
		if(name_eq_ci(e->d_name, BI_PACK_NAME))
			count++;
	}
	closedir(d);
	return count;
}

/* Boot (and before every import). At most ONE rename, and only when the pack
 * slot is provably empty: the archive our marker names goes back under the
 * old pack's exact spelling. Without a marker, an EARLIER version's hidden
 * backup (.beta-import-old, the only copy after a cut between its renames)
 * goes back the same way. Never deletes a folder. The marker is removed in
 * exactly one case: after the rename, once the slot verifiably holds the
 * restored folder. It is never removed on an error, on "not found", or when
 * both names exist (kept; the next import replaces its own settled marker).
 * Returns BI_RECOVER_OK when an import may go on; the other values block it:
 * nothing was proven safe (fail closed). */
static char s_recover_missing[BI_MARKER_FIELD];
const char* bi_recover_missing_archive(void) { return s_recover_missing; }

enum bi_recover_result bi_recover(const struct bi_paths* paths) {
	char marker[BI_PATH_MAX], from[BI_PATH_MAX], to[BI_PATH_MAX];
	char id[BI_MARKER_ID], archive[BI_MARKER_FIELD], original[BI_MARKER_FIELD];
	struct stat st;
	s_recover_missing[0] = '\0';
	if(!join(marker, sizeof(marker), paths->packs_dir, BI_MARKER_NAME))
		return BI_RECOVER_ERROR;
	int have = stat3(marker, &st);
	if(have < 0) {
		fs_fail("recover.marker", marker, marker, errno);
		return BI_RECOVER_ERROR;
	}
	if(have == 1) {
		if(!S_ISREG(st.st_mode) || !marker_read(marker, id, archive, original)
		   || !join(from, sizeof(from), paths->packs_dir, archive)
		   || !join(to, sizeof(to), paths->packs_dir, original)) {
			fprintf(stderr, "beta_import: recover: '%s' is not a marker this "
							"importer wrote: left alone, nothing moved\n", marker);
			return BI_RECOVER_UNKNOWN_MARKER;
		}
	} else if(!join(from, sizeof(from), paths->packs_dir, BI_OLD_NAME)
			  || !join(to, sizeof(to), paths->packs_dir, BI_PACK_NAME))
		return BI_RECOVER_ERROR;
	int there = stat3(from, &st);
	if(there < 0) {
		fs_fail("recover.archive", from, to, errno);
		return BI_RECOVER_ERROR;
	}
	if(have == 0 && (there == 0 || !S_ISDIR(st.st_mode)))
		return BI_RECOVER_OK; /* no marker, no stranded backup: nothing to do */
	int names = count_pack_names(paths->packs_dir);
	if(names < 0) {
		fs_fail("recover.scan", paths->packs_dir, to, errno);
		return BI_RECOVER_ERROR;
	}
	if(names > 0) {
		/* The slot is occupied: a cut before the first rename, a finished
		 * import, or two names for one folder after a torn rename. Nothing
		 * to restore; everything (the marker too) is kept. */
		if(have == 1 && there == 1)
			fprintf(stderr, "beta_import: recover: '%s' and a Beta-1.7.3 pack "
							"both exist: both kept\n", from);
		return BI_RECOVER_OK;
	}
	if(there == 0 || !S_ISDIR(st.st_mode)) {
		/* Our marker, an empty slot, and no archive folder to see: maybe a
		 * transient read error. Keep the marker; try again next time. */
		fprintf(stderr, "beta_import: recover: the pack slot is empty and '%s' "
						"is not there: marker kept\n", from);
		snprintf(s_recover_missing, sizeof(s_recover_missing), "%s", archive);
		return BI_RECOVER_ERROR;
	}
	if(!rename_logged("recover.restore", from, to) || !is_dir3(to))
		return BI_RECOVER_ERROR;
	fprintf(stderr, "beta_import: recover: restored '%s' as '%s'\n", from, to);
	if(have == 1)
		marker_remove_own(marker, id);
	return BI_RECOVER_OK;
}

/* ---- keep the old pack's sounds (IMPORT-KEEP-SOUNDS) ---------------------
 * The new pack takes the previous Beta pack's place. A jar-only re-import (or
 * one whose sounds were skipped for memory) would therefore leave the
 * player without sound/, music/ and records/ files. Before the manifest is written,
 * every such file of the previous pack that staging does NOT already have is
 * COPIED into staging (the new import wins per file; the old pack is only
 * read, so a failure leaves it whole). Sources, first wins: the Beta-1.7.3
 * folder and an earlier helper's "Beta 1.7.3" with a manifest, both ONLY at
 * the paths bi_resolve_packs recorded (no second lookup).
 * Fail closed: a stat/lookup/opendir/readdir error on the old pack is never
 * read as "absent" or "end of folder"; it fails the import, nothing changes.
 * Own walker, not list_files: one shared path-buffer pair on the heap (small
 * frames, no path list) and a depth cap (Beta audio trees are <= 3 deep; the
 * Wii worker stack is 64 KiB). Deeper fails closed. */
#define BI_CARRY_MAX_DEPTH 8
#define BI_CARRY_BUF 16384

struct carry {
	char from[BI_PATH_MAX]; /* grown and cut back in place while walking */
	char to[BI_PATH_MAX];
	uint8_t* buf;
	int kept;
	bi_ctx* ctx;
};

static bool carry_file(const char* from, const char* to, uint8_t* buf,
					   size_t buf_len) {
	char dir[BI_PATH_MAX];
	snprintf(dir, sizeof(dir), "%s", to);
	char* slash = strrchr(dir, '/');
	if(slash) {
		*slash = '\0';
		if(!bi_mkdirs(dir))
			return false;
	}
	FILE* in = fopen(from, "rb");
	FILE* out = in ? fopen(to, "wb") : NULL;
	bool ok = out != NULL;
	size_t n;
	while(ok && (n = fread(buf, 1, buf_len, in)) > 0)
		ok = fwrite(buf, 1, n, out) == n;
	if(in && ferror(in))
		ok = false;
	if(in)
		fclose(in);
	if(out && fclose(out) != 0)
		ok = false;
	if(!ok && out)
		remove(to);
	return ok;
}

/* Appends "/name" to both paths; false when either would not fit. */
static bool carry_push(struct carry* c, const char* name) {
	size_t fl = strlen(c->from), tl = strlen(c->to), nl = strlen(name);
	if(fl + 1 + nl >= sizeof(c->from) || tl + 1 + nl >= sizeof(c->to))
		return false;
	c->from[fl] = '/';
	memcpy(c->from + fl + 1, name, nl + 1);
	c->to[tl] = '/';
	memcpy(c->to + tl + 1, name, nl + 1);
	return true;
}

static bool carry_walk(struct carry* c, int depth) {
	if(depth > BI_CARRY_MAX_DEPTH)
		return carry_fail(c->ctx, "folders nested too deep", c->from);
	DIR* d = opendir(c->from);
	if(!d)
		return carry_fail(c->ctx, "can't open a folder", c->from);
	size_t fl = strlen(c->from), tl = strlen(c->to);
	bool ok = true;
	while(ok) {
		errno = 0;
		struct dirent* e = readdir(d);
		if(!e) {
			if(errno) /* a read error is never the end of the folder */
				ok = carry_fail(c->ctx, "can't read a folder", c->from);
			break;
		}
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		if(bi_cancel_requested(c->ctx)) {
			ok = false;
			break;
		}
		if(!json_safe(e->d_name) || !carry_push(c, e->d_name)) {
			ok = carry_fail(c->ctx, "unusual file name", e->d_name);
			break;
		}
		struct stat st;
		if(stat3(c->from, &st) != 1) /* listed, so absent is an error too */
			ok = carry_fail(c->ctx, "can't read a file", c->from);
		else if(S_ISDIR(st.st_mode)) {
			int there = stat3(c->to, &st);
			if(there < 0)
				ok = carry_fail(c->ctx, "can't check the new pack", c->to);
			else if(there == 1 && !S_ISDIR(st.st_mode))
				ok = carry_fail(c->ctx, "a new file is where your old folder is",
								c->to);
			else
				ok = carry_walk(c, depth + 1);
		} else if(!S_ISREG(st.st_mode))
			ok = carry_fail(c->ctx, "unusual file", c->from);
		else {
			int there = stat3(c->to, &st);
			if(there < 0)
				ok = carry_fail(c->ctx, "can't check the new pack", c->to);
			else if(there == 1 && !S_ISREG(st.st_mode))
				ok = carry_fail(c->ctx, "a new folder is where your old file is",
								c->to);
			else if(there == 0) { /* else the new import (or an earlier source) wins */
				if(carry_file(c->from, c->to, c->buf, BI_CARRY_BUF))
					c->kept++;
				else
					ok = carry_fail(c->ctx, "copy failed, is the card full?",
									c->from);
			}
		}
		c->from[fl] = '\0';
		c->to[tl] = '\0';
	}
	closedir(d);
	return ok;
}

static int carry_old_sounds(const struct bi_resolved* r, const char* staging,
							bi_ctx* ctx) {
	static const char* const kinds[3] = {"sound", "music", "records"};
	const char* sources[2];
	int n_sources = 0;
	struct stat st;
	if(r->has_pack)
		sources[n_sources++] = r->pack;
	if(r->has_legacy) { /* only one the helper/importer wrote (manifest) */
		char legacy_manifest[BI_PATH_MAX];
		if(!join(legacy_manifest, sizeof(legacy_manifest), r->legacy,
				 BI_MANIFEST)) {
			errno = ENAMETOOLONG;
			carry_fail(ctx, "path too long", r->legacy);
			return -1;
		}
		int legacy = stat3(legacy_manifest, &st);
		if(legacy < 0) {
			carry_fail(ctx, "can't look for the old pack", legacy_manifest);
			return -1;
		}
		if(legacy == 1 && S_ISREG(st.st_mode))
			sources[n_sources++] = r->legacy;
	}
	if(n_sources == 0)
		return 0;
	struct carry* c = malloc(sizeof(*c)); /* 1 KiB of paths: heap, not stack */
	uint8_t* buf = malloc(BI_CARRY_BUF);
	if(!c || !buf) {
		free(c);
		free(buf);
		bi_progress_set(ctx, BI_FAILED, 0, 0,
			"Not enough memory to keep your existing Beta sounds. Nothing was changed.");
		return -1;
	}
	c->buf = buf;
	c->kept = 0;
	c->ctx = ctx;
	bi_progress_set(ctx, BI_SWAPPING, 0, 0, "Keeping your existing sounds");
	bool ok = true;
	for(int s = 0; ok && s < n_sources; s++) {
		for(int k = 0; ok && k < 3; k++) {
			if(!join(c->from, sizeof(c->from), sources[s], kinds[k])
			   || !join(c->to, sizeof(c->to), staging, kinds[k])) {
				ok = carry_fail(ctx, "path too long", sources[s]);
				break;
			}
			int top = stat3(c->from, &st);
			if(top < 0)
				ok = carry_fail(ctx, "can't read a folder", c->from);
			else if(top == 1 && S_ISDIR(st.st_mode)) {
				int there = stat3(c->to, &st);
				if(there < 0)
					ok = carry_fail(ctx, "can't check the new pack", c->to);
				else if(there == 1 && !S_ISDIR(st.st_mode))
					ok = carry_fail(ctx, "a new file is where your old folder is",
									c->to);
				else
					ok = carry_walk(c, 1);
			}
			/* absent, or a plain file named like the folder: no audio there */
		}
	}
	int kept = c->kept;
	free(buf);
	free(c);
	if(!ok)
		return -1;
	if(kept > 0)
		fprintf(stderr, "[beta_import] kept %d existing sound/music/record files\n",
				kept);
	ctx_lock(ctx);
	ctx->p.sounds_kept = kept;
	ctx_unlock(ctx);
	return kept;
}

/* ---- the pipeline --------------------------------------------------------- */

static bi_state finish(bi_ctx* ctx, const char* staging, bi_state st,
					   const char* msg) {
	/* Scratch this run created; kept once its rename into place was tried
	 * (a failed rename may still have published the name). */
	if(st != BI_DONE && staging && !ctx->publish_attempted)
		bi_rmtree(staging);
	if(st == BI_CANCELLED)
		msg = "Import cancelled. Nothing was changed.";
	ctx_lock(ctx);
	ctx->p.state = st;
	if(msg)
		snprintf(ctx->p.msg, sizeof(ctx->p.msg), "%s", msg);
	ctx_unlock(ctx);
	return st;
}

bi_state bi_run_import(const struct bi_paths* paths, bi_ctx* ctx) {
	ctx->assets_dir = paths->assets_dir;
	s_sound_stub_ran = false;
	ctx->publish_attempted = false;
	set_archived(ctx, "");
	bi_progress_set(ctx, BI_SCANNING, 0, 0, "Looking for b1.7.3.jar");
	/* An interrupted swap that could not be repaired, or a file at the marker
	 * path that is not ours, blocks the import (fail closed). */
	enum bi_recover_result recovered = bi_recover(paths);
	if(recovered == BI_RECOVER_ERROR && bi_recover_missing_archive()[0]) {
		/* IMPSAFE-MSG (R183 P2): our own marker names a backup that is gone
		 * and the pack slot is empty. Recovery keeps the marker (the folder
		 * may only be unreadable right now), so this refusal repeats on every
		 * import: say which folder is missing and the way out. */
		char msg[sizeof(ctx->p.msg)];
		snprintf(msg, sizeof(msg),
				 "Backup %.20s is missing. Put it back, or delete "
				 "texturepacks/" BI_MARKER_NAME ". Nothing was changed.",
				 bi_recover_missing_archive());
		fprintf(stderr, "[beta_import] safe swap: the marker names a missing "
						"backup %s: %s\n", bi_recover_missing_archive(),
				paths->packs_dir);
		bi_progress_set(ctx, BI_FAILED, 0, 0, msg);
		return finish(ctx, NULL, BI_FAILED, NULL);
	}
	if(recovered != BI_RECOVER_OK) {
		errno = 0;
		safe_fail(ctx,
				  recovered == BI_RECOVER_UNKNOWN_MARKER
					  ? "an unknown .beta-import-swap file is in the way"
					  : "an interrupted import could not be repaired",
				  paths->packs_dir);
		return finish(ctx, NULL, BI_FAILED, NULL);
	}

	char jar[BI_PATH_MAX];
	errno = 0;
	if(!bi_find_jar(paths, jar, sizeof(jar))) {
		if(errno == E2BIG)
			return finish(ctx, NULL, BI_FAILED,
				"Too many files in beta (256 entries). Put the jar at beta/b1.7.3.jar.");
		return finish(
			ctx, NULL, BI_FAILED,
			storage_message(
				"No jar found. Copy b1.7.3.jar to sd:/apps/cavex-recrafted/beta/ first.",
				"No jar found. Copy b1.7.3.jar to usb:/apps/cavex-recrafted/beta/ first."));
	}
	if(!bi_mkdirs(paths->packs_dir))
		return finish(
			ctx, NULL, BI_FAILED,
			storage_message(
				"Can't create the texturepacks folder on the SD card.",
				"Can't create the texturepacks folder on the USB drive."));
	/* Resolve the previous pack ONCE, before anything is staged. */
	struct bi_resolved resolved;
	if(!bi_resolve_packs(paths, ctx, &resolved))
		return finish(ctx, NULL, BI_FAILED, NULL);
	/* A fresh staging folder this run creates itself. One found on the card
	 * (a cut during an earlier import) is left alone, never cleared. */
	char staging[BI_PATH_MAX];
	int fresh = fresh_name(staging, sizeof(staging), paths->packs_dir,
						   BI_STAGING_NAME, 0);
	if(fresh < 0 && errno == ENAMETOOLONG)
		return finish(ctx, NULL, BI_FAILED,
					  storage_message("SD card path too long.",
									  "USB drive path too long."));
	if(fresh == 0)
		return finish(
			ctx, NULL, BI_FAILED,
			"Too many unfinished imports in texturepacks. Delete the "
			".beta-import-tmp folders on a PC. Nothing was changed.");
	if(fresh < 0 || bi_mkdir(staging) != 0)
		return finish(
			ctx, NULL, BI_FAILED,
			storage_message(
				"Can't write to the SD card. Is it locked or full?",
				"Can't write to the USB drive. Is it locked or full?"));
	if(bi_cancel_requested(ctx))
		return finish(ctx, staging, BI_CANCELLED, NULL);

	if(!bi_jar_extract_textures(jar, staging, ctx))
		return finish(ctx, staging,
					  bi_cancel_requested(ctx) ? BI_CANCELLED : BI_FAILED,
					  NULL);
	ctx_lock(ctx);
	ctx->p.textures_found = true;
	ctx_unlock(ctx);

	/* SEASONAL-BETACOMPOSE: the holiday looks, from the staged jar tiles and
	 * our bundled CC0 layers, into staging/seasonal/ (no layers: nothing). */
	uint64_t season_written = 0;
	enum bi_season_result season = bi_season_compose(staging, ctx, &season_written);
	if(season != BI_SEASON_OK)
		return finish(ctx, staging,
					  season == BI_SEASON_CANCELLED || bi_cancel_requested(ctx)
						  ? BI_CANCELLED
						  : BI_FAILED,
					  NULL);

	int sounds = 0;
	bool have_resources = is_dir(paths->resources_dir);
	if(have_resources) {
		bi_progress_set(ctx, BI_SOUNDS, 0, 0, "Converting sounds");
		sounds = bi_sounds_import(paths->resources_dir, staging, ctx);
		if(sounds < 0) {
			bool said = ctx->p.state == BI_FAILED; /* B set the reason */
			return finish(ctx, staging,
						  bi_cancel_requested(ctx) ? BI_CANCELLED : BI_FAILED,
						  said ? NULL : "The sounds could not be read, so nothing was changed. "
						  "Check your resources or assets folder.");
		}
	}
	/* Resources first (legacy compatibility), then fixed whole-folder roots.
	 * No merge: the first nonempty source defines the complete sound pack.
	 * Stop if an earlier root already attempted sounds and skipped them for
	 * memory, so secondary roots never re-attempt and double-count OOM skips. */
	char roots[3][BI_PATH_MAX];
	source_roots(paths, roots);
	for(size_t r = 0; r < 3 && sounds == 0 && ctx->p.sounds_skipped_memory == 0; r++) {
		char input[BI_PATH_MAX];
		if(join(input, sizeof(input), roots[r], "resources")
		   && strcmp(input, paths->resources_dir) && is_dir(input)) {
			have_resources = true;
			bi_progress_set(ctx, BI_SOUNDS, 0, 0, "Converting sounds");
			sounds = bi_sounds_import(input, staging, ctx);
		}
		if(sounds == 0 && ctx->p.sounds_skipped_memory == 0
		   && join(input, sizeof(input), roots[r], "assets"))
			sounds = bi_assets_import(input, staging, ctx);
		if(sounds < 0)
			return finish(ctx, staging, bi_cancel_requested(ctx) ? BI_CANCELLED : BI_FAILED, NULL);
	}
	ctx_lock(ctx);
	ctx->p.sounds_imported = sounds > 0;
	ctx->p.sounds_count = sounds;
	ctx_unlock(ctx);
	/* Never lose the player's sounds: carry what the new import lacks. */
	int kept = carry_old_sounds(&resolved, staging, ctx);
	if(kept < 0)
		return finish(ctx, staging,
					  bi_cancel_requested(ctx) ? BI_CANCELLED : BI_FAILED,
					  NULL);

	char why[64];
	if(!validate_staging(staging, why, sizeof(why))
	   || !bi_season_validate(staging, season_written, why, sizeof(why))) {
		char msg[128];
		snprintf(msg, sizeof(msg),
			"The new pack is incomplete: %s is missing. Is your jar really Beta 1.7.3?", why);
		return finish(ctx, staging, BI_FAILED, msg);
	}
	/* jar stem, like helper source.name for a zip (Path.stem) */
	const char* base = strrchr(jar, '/');
	base = base ? base + 1 : jar;
	char stem[128];
	snprintf(stem, sizeof(stem), "%.100s", base);
	char* dot = strrchr(stem, '.');
	if(dot)
		*dot = '\0';
	bi_progress_set(ctx, BI_SWAPPING, 0, 0, "Checking the new pack");
	if(!write_manifest(staging, stem, ctx))
		return finish(
			ctx, staging, bi_cancel_requested(ctx) ? BI_CANCELLED : BI_FAILED,
			storage_message("Can't verify the new pack on the SD card.",
							"Can't verify the new pack on the USB drive."));
	/* Past this point cancel is ignored: the swap is two renames. */
	bi_progress_set(ctx, BI_SWAPPING, 0, 0, "Installing the pack");
	if(!bi_swap_into_place(paths, staging, &resolved, ctx)) {
		char where[128];
		if(!ctx->publish_attempted) /* refused before any rename: msg is set */
			return finish(ctx, staging, BI_FAILED, NULL);
		if(!ctx->p.archived[0])
			return finish(
				ctx, staging, BI_FAILED,
				storage_message(
					"Can't install the pack on the SD card. Your previous "
					"pack is unchanged.",
					"Can't install the pack on the USB drive. Your previous "
					"pack is unchanged."));
		/* Install and roll-back both failed: the pack is whole in its
		 * archive; the next start (bi_recover) puts it back. */
		snprintf(where, sizeof(where),
				 "Can't install the new pack. Your previous pack is kept as "
				 "texturepacks/%s.", ctx->p.archived);
		return finish(ctx, staging, BI_FAILED, where);
	}

	const char* msg;
	char skipped_msg[128];
	if(ctx->p.sounds_skipped_memory > 0) {
		snprintf(skipped_msg, sizeof(skipped_msg),
			"Textures imported. %d sounds were skipped: the Wii ran out of memory.%s",
			ctx->p.sounds_skipped_memory,
			kept > 0 ? " Your existing Beta sounds were kept." : "");
		msg = skipped_msg;
	} else if(sounds > 0 && kept > 0)
		msg = "Beta 1.7.3 textures and sounds imported. Your other existing Beta sounds were kept.";
	else if(sounds > 0)
		msg = "Beta 1.7.3 textures and sounds imported.";
	else if(kept > 0)
		msg = "Textures imported. Your existing Beta sounds were kept.";
	else if(have_resources && s_sound_stub_ran)
		msg = "Textures imported. Sounds: not yet in this build.";
	else if(have_resources)
		msg = "Textures imported. That resources folder has no sounds. "
			"Copy the full .minecraft/resources folder again (see help page).";
	else
		msg = storage_message(
			"Textures imported. For sounds on SD: beta/resources, "
			"beta/.minecraft/resources, or assets/indexes/pre-1.6.json + objects/.",
			"Textures imported. For sounds on USB: beta/resources, "
			"beta/.minecraft/resources, or assets/indexes/pre-1.6.json + objects/.");
	return finish(ctx, NULL, BI_DONE, msg);
}

/* ---- BLUR-TOPUP r3: the worn-pumpkin sheet for a pack imported before it ----
 * A player who imported before misc/pumpkinblur.png joined bi_textures
 * (PARITY-HANDSON) keeps that pack. Rounds 1 and 2 added the file to the
 * pack at boot; both were rejected (FAT safety), so NOTHING IS WRITTEN now.
 * When textures load, a pack this importer made that has no
 * misc/pumpkinblur.png gets the sheet read straight from the player's own
 * jar, in memory, if the jar is still where the importer finds it
 * (bi_find_jar). Otherwise the texture loader's normal pack-then-bundled
 * read supplies the bundled view. Nothing Mojang made is shipped.
 *
 * "This importer made it": .cavewii-pack.json has exactly the shape
 * write_manifest() above writes (unchanged since the first importer,
 * 819b91c91) and lists the pack's own terrain.png with its real size. The
 * PC Pack Helper's manifest (its source carries a sha256) is refused. */

/* The fixed text of write_manifest(): keep these in step with it
 * (test_beta_import_e2e runs the real importer through this check). */
#define BI_OWN_MANIFEST_MAX (2L * 1024L * 1024L)
static const char k_man_head[] = "{\n  \"files\": [\n";
static const char k_man_tail[] =
	"\n  ],\n  \"look\": \"crisp\",\n  \"name\": \"" BI_PACK_DISPLAY "\",\n"
	"  \"schema_version\": 1,\n  \"source\": {\n"
	"    \"kind\": \"zip\",\n    \"name\": \"";
static const char k_man_end[] = "\"\n  }\n}\n";
static const char k_man_terrain[] =
	"    {\n      \"path\": \"terrain.png\",\n      \"sha256\": \"";
static const char k_man_size[] = "\",\n      \"size\": ";

static const char* own_find(const char* hay, size_t hay_len,
							  const char* needle, size_t needle_len) {
	for(size_t i = 0; i + needle_len <= hay_len; i++)
		if(hay[i] == needle[0] && memcmp(hay + i, needle, needle_len) == 0)
			return hay + i;
	return NULL;
}

/* m is n bytes plus a NUL. */
static bool own_manifest_shape(const char* m, size_t n, long terrain_size) {
	const size_t hl = sizeof(k_man_head) - 1, tl = sizeof(k_man_tail) - 1,
				 el = sizeof(k_man_end) - 1, rl = sizeof(k_man_terrain) - 1,
				 sl = sizeof(k_man_size) - 1;
	if(n < hl + tl + el + 1 || memcmp(m, k_man_head, hl) != 0
	   || memcmp(m + n - el, k_man_end, el) != 0)
		return false;
	const char* tail = own_find(m + hl, n - hl, k_man_tail, tl);
	if(!tail)
		return false;
	/* "source": {"name": "<jar stem>"}: non-empty, the last thing in the
	 * file, plain characters only (json_safe at write time). */
	const char* stem = tail + tl;
	const char* stem_end = m + n - el;
	if(stem >= stem_end)
		return false;
	for(const char* c = stem; c < stem_end; c++)
		if((unsigned char)*c < 0x20 || *c == '"' || *c == '\\')
			return false;
	/* The files list holds this pack's terrain.png row, with its size. */
	const char* row = own_find(m + hl, (size_t)(tail - (m + hl)),
								 k_man_terrain, rl);
	if(!row || (size_t)(m + n - row) < rl + 64 + sl + 1)
		return false;
	row += rl;
	for(int i = 0; i < 64; i++)
		if(!isxdigit((unsigned char)row[i]))
			return false;
	if(memcmp(row + 64, k_man_size, sl) != 0)
		return false;
	char* end = NULL;
	long listed = strtol(row + 64 + sl, &end, 10);
	return end != row + 64 + sl && memcmp(end, "\n    }", 6) == 0
		&& listed == terrain_size;
}

bool bi_pack_is_importers(const char* pack) {
	char p[BI_PATH_MAX];
	struct stat st;
	if(!join(p, sizeof(p), pack, "terrain.png") || stat(p, &st) != 0
	   || !S_ISREG(st.st_mode))
		return false;
	long terrain_size = (long)st.st_size;
	if(!join(p, sizeof(p), pack, BI_MANIFEST) || stat(p, &st) != 0
	   || !S_ISREG(st.st_mode) || st.st_size <= 0
	   || st.st_size > BI_OWN_MANIFEST_MAX)
		return false;
	size_t n = (size_t)st.st_size;
	char* m = malloc(n + 1);
	FILE* f = m ? fopen(p, "rb") : NULL;
	bool ok = f && fread(m, 1, n, f) == n;
	if(f)
		fclose(f);
	if(ok) {
		m[n] = '\0';
		ok = own_manifest_shape(m, n, terrain_size);
	}
	free(m);
	return ok;
}

uint8_t* bi_pack_blur_from_jar(const struct bi_paths* paths, const char* pack,
							   size_t* w, size_t* h, enum bi_blur_src* src) {
	char p[BI_PATH_MAX];
	struct stat st;
	*w = *h = 0;
	/* The pack's own sheet always wins; "can't tell" counts as "has". */
	if(!join(p, sizeof(p), pack, BI_BLUR_DEST) || stat3(p, &st) != 0) {
		*src = BI_BLUR_PACK_HAS;
		return NULL;
	}
	if(!bi_pack_is_importers(pack)) {
		*src = BI_BLUR_NOT_IMPORTER;
		return NULL;
	}
	char jar[BI_PATH_MAX];
	if(!bi_find_jar(paths, jar, sizeof(jar))) {
		*src = BI_BLUR_NO_JAR; /* gone, unreadable, or not a Beta 1.7.3 jar */
		return NULL;
	}
	bool no_entry = false;
	char why[160];
	uint8_t* px = bi_jar_read_texture_rgba(jar, BI_BLUR_DEST, w, h, &no_entry,
										   why, sizeof(why));
	*src = px ? BI_BLUR_FROM_JAR : no_entry ? BI_BLUR_NO_ENTRY : BI_BLUR_BAD_JAR;
	if(!px)
		fprintf(stderr, "beta_import: pumpkin view not read from '%s': %s; "
				"the bundled view is used\n", jar, why);
	return px;
}

/* ---- public API (main thread) ---------------------------------------------- */

static struct thread_mutex s_lock;
static bool s_lock_ready;
static bi_ctx s_ctx;
static struct thread s_thread;
static bool s_thread_live; /* created and not yet joined */
static bool s_worker_done; /* under s_lock; terminal progress can precede cleanup */
static bool s_select_pending;
static bi_select_fn s_selector;

static void* worker(void* arg) {
	(void)arg;
	struct bi_paths paths;
	bi_default_paths(&paths);
	bi_run_import(&paths, &s_ctx);
	thread_mutex_lock(&s_lock);
	s_worker_done = true;
	thread_mutex_unlock(&s_lock);
	return NULL;
}

static bool terminal(bi_state s) {
	return s == BI_IDLE || s == BI_DONE || s == BI_FAILED
		|| s == BI_CANCELLED;
}

void beta_import_set_selector(bi_select_fn fn) {
	s_selector = fn;
}

void beta_import_recover(void) {
	struct bi_paths paths;
	bi_default_paths(&paths);
	bi_recover(&paths);
}

uint8_t* beta_import_pack_blur(const char* pack_dir, size_t* width,
							   size_t* height, bool* importer_pack) {
	struct bi_paths paths;
	bi_default_paths(&paths);
	enum bi_blur_src src;
	uint8_t* px = bi_pack_blur_from_jar(&paths, pack_dir, width, height, &src);
	*importer_pack = src != BI_BLUR_PACK_HAS && src != BI_BLUR_NOT_IMPORTER;
	if(px)
		fprintf(stderr, "beta_import: pumpkin view of '%s' read from the "
				"player's jar (memory only)\n", pack_dir);
	return px;
}

bool beta_import_available(void) {
	struct bi_paths paths;
	bi_default_paths(&paths);
	char jar[BI_PATH_MAX];
	errno = 0;
	bool found = bi_find_jar(&paths, jar, sizeof(jar));
	return found || errno == E2BIG; /* offer the actionable capped-scan refusal */
}

bool beta_import_start(void) {
	if(!s_lock_ready) {
		if(!thread_mutex_init(&s_lock))
			return false;
		s_lock_ready = true;
	}
	if(s_thread_live)
		return false; /* busy (or finished but not yet polled) */
	thread_mutex_lock(&s_lock);
	memset(&s_ctx, 0, sizeof(s_ctx));
	s_worker_done = false;
	s_ctx.before_asset_cleanup = s_asset_cleanup_hook;
	s_ctx.lock = &s_lock;
	s_ctx.p.state = BI_SCANNING;
	snprintf(s_ctx.p.msg, sizeof(s_ctx.p.msg), "Starting");
	thread_mutex_unlock(&s_lock);
	s_select_pending = false;
	if(!thread_create(&s_thread, worker, NULL, BI_THREAD_PRIORITY)) {
		bi_progress_set(&s_ctx, BI_FAILED, 0, 0,
						"Can't start the import (out of memory).");
		return false;
	}
	s_thread_live = true;
	s_select_pending = true;
	return true;
}

void beta_import_poll(bi_progress* out) {
	if(!s_lock_ready) {
		memset(out, 0, sizeof(*out));
		out->state = BI_IDLE;
		return;
	}
	thread_mutex_lock(&s_lock);
	*out = s_ctx.p;
	bool worker_done = s_worker_done;
	thread_mutex_unlock(&s_lock);
	if(s_thread_live && !worker_done && terminal(out->state)) {
		/* Phase errors/cancel can publish a reason before deleting scratch.
		 * Keep rendering and forbid dismiss/restart until that work ends. */
		out->state = BI_SWAPPING;
		out->done = out->total = 0;
		snprintf(out->msg, sizeof(out->msg), "Cleaning up the import...");
	}
	if(s_thread_live && worker_done && terminal(out->state)) {
		thread_join(&s_thread); /* the worker has returned: prompt */
		s_thread_live = false;
	}
	if(!s_thread_live && s_select_pending && out->state == BI_DONE) {
		s_select_pending = false;
		/* IMPORT-SAFE: an earlier "Beta 1.7.3" folder is kept as it is; it is
		 * no longer hidden or deleted after the new pack is selected. */
		bool selected = s_selector && s_selector("texturepacks/" BI_PACK_NAME);
		if(!selected) {
			char done_msg[sizeof(out->msg)];
			thread_mutex_lock(&s_lock);
			memcpy(done_msg, s_ctx.p.msg, sizeof(done_msg));
			snprintf(s_ctx.p.msg, sizeof(s_ctx.p.msg), "%.80s %s", done_msg,
					 "Pick Beta 1.7.3 in Texture Packs.");
			*out = s_ctx.p;
			thread_mutex_unlock(&s_lock);
		}
	}
}

void beta_import_cancel(void) {
	bi_cancel_set(&s_ctx);
}
