/*
	LODEPNG-ENCODER-SWEEP: no PNG the game writes can be damaged by running
	out of memory, and a failed write never touches the file already there.

	lodepng's ENCODER loses data when an allocation fails and still reports
	success (lodepng.c WRITEBIT: "this ignores potential out of memory
	errors") and can crash (bpmnode_sort, unchecked malloc). Every encoder
	use is routed through source/platform/png_write.c (zlib deflate).

	1. Backdrop publish, the path with no load service (texture.c
	   tex_backdrop_publish -> tex_scene_backdrop_publish, which writes
	   <pack>/.cavewii/backdrop/menu-background.png to the card): one
	   allocation of the publish fails per call (all of the first 150, then
	   evenly spaced, then the last). Each call either publishes the NEW
	   image exactly, or reports a failure with the OLD published pair still
	   in place and byte-identical, and no temp left. Never a damaged file.
	2. png_write_rgba8_file (the writer main.c's screenshots, the backdrop
	   selftest and loading_notice.c now use) over an existing file: every
	   allocation faulted; the result is the new PNG exactly, or a failure
	   with the old file byte-identical and no temp. A failed write of the
	   temp (short write) leaves the old file too.
	3. Evidence for the call those sites used before (argv[2] "evidence",
	   manual: it can crash): the same sweep over lodepng_encode32_file,
	   counting damaged / clobbered results.
	4. Source gate: no lodepng_encode* call is left in source/ outside
	   lodepng itself, with no exception (IMPORT-LODEPNG merged in
	   INTEG-1122 batch 8; the importer encodes with png_write.c).

	Usage: test_png_write_oom <repo root> [evidence]
*/

#undef NDEBUG
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "game/game_state.h"
#include "lodepng/lodepng.h"
#include "platform/png_write.h"
#include "platform/texture.h"
#include "support/test_fixture_dir.h"

#include <GL/glew.h>
void GLAPIENTRY glGenTextures(GLsizei n, GLuint* ids) {
	for(GLsizei i = 0; i < n; i++) ids[i] = (GLuint)(i + 1);
}
void GLAPIENTRY glDeleteTextures(GLsizei n, const GLuint* ids) { (void)n; (void)ids; }
void GLAPIENTRY glBindTexture(GLenum target, GLuint id) { (void)target; (void)id; }
void GLAPIENTRY glTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w,
							 GLsizei h, GLint border, GLenum fmt, GLenum type,
							 const void* px) {
	(void)target, (void)level, (void)ifmt, (void)w, (void)h, (void)border,
		(void)fmt, (void)type, (void)px;
}
void GLAPIENTRY glTexParameteri(GLenum target, GLenum pname, GLint v) {
	(void)target, (void)pname, (void)v;
}
GLenum GLAPIENTRY glGetError(void) { return GL_NO_ERROR; }

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir(p, 0755)
#endif

struct game_state gstate;

static int failures;
#define CHECK(c)                                                               \
	do {                                                                       \
		if(!(c)) {                                                             \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);       \
			failures++;                                                        \
		}                                                                      \
	} while(0)

/* ---- allocation seam: counts and faults only inside an armed window ----- */
void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
static bool s_armed, s_fired;
static long s_count, s_fail_at;
static bool inject(void) {
	if(!s_armed)
		return false;
	s_count++;
	if(s_fail_at && s_count == s_fail_at) {
		s_fired = true;
		return true;
	}
	return false;
}
void* __wrap_malloc(size_t n) { return inject() ? NULL : __real_malloc(n); }
void* __wrap_calloc(size_t a, size_t b) { return inject() ? NULL : __real_calloc(a, b); }
void* __wrap_realloc(void* p, size_t n) { return inject() ? NULL : __real_realloc(p, n); }

/* fwrite seam: the next write to a file whose name ends ".tmp" is short */
size_t __real_fwrite(const void*, size_t, size_t, FILE*);
FILE* __real_fopen(const char*, const char*);
static bool s_short_tmp;
static FILE* s_tmp_file;
/* Round 2 (Astra r1): file-operation faults. While s_ops_armed, the k-th
 * call of one kind fails: rename / remove (any path), fflush / fclose (only
 * streams opened for writing). fclose still closes the stream. */
enum fs_op { FS_RENAME, FS_REMOVE, FS_FFLUSH, FS_FCLOSE, FS_STAT, FS_COUNT };
static const char* const k_fs_name[FS_COUNT] = {"rename", "remove", "fflush", "fclose",
												"stat"};
static bool s_ops_armed;
static long s_op_count[FS_COUNT];
static int s_op_kind = -1;
static long s_op_at;
static bool s_op_fired;
/* Round 4: an optional SECOND fault in the same call: the s_op2_at-th call
 * of kind s_op2_kind made AFTER the first fault fired (-1 = none). */
static int s_op2_kind = -1;
static long s_op2_at, s_op2_seen;
static bool s_op2_fired;
static FILE* s_wfiles[16];
static bool op_fault(enum fs_op k) {
	if(!s_ops_armed)
		return false;
	s_op_count[k]++;
	if((int)k == s_op_kind && s_op_count[k] == s_op_at) {
		s_op_fired = true;
		return true;
	}
	if(s_op_fired && (int)k == s_op2_kind && ++s_op2_seen == s_op2_at) {
		s_op2_fired = true;
		return true;
	}
	return false;
}
static void ops_arm(int k1, long at1, int k2, long at2) {
	memset(s_op_count, 0, sizeof(s_op_count));
	s_op_kind = k1;
	s_op_at = at1;
	s_op_fired = false;
	s_op2_kind = k2;
	s_op2_at = at2;
	s_op2_seen = 0;
	s_op2_fired = false;
	s_ops_armed = true;
}
static void ops_disarm(void) {
	s_ops_armed = false;
	s_op_kind = -1;
	s_op2_kind = -1;
}
static bool is_wfile(FILE* f, bool drop) {
	for(int i = 0; i < 16; i++)
		if(f && s_wfiles[i] == f) {
			if(drop)
				s_wfiles[i] = NULL;
			return true;
		}
	return false;
}
int __real_rename(const char*, const char*);
int __wrap_rename(const char* a, const char* b) {
	if(op_fault(FS_RENAME)) {
		errno = EACCES;
		return -1;
	}
	/* r3: like Wii FAT (and MSVCRT), never rename onto an existing name */
	FILE* t = __real_fopen(b, "rb");
	if(t) {
		fclose(t);
		errno = EEXIST;
		return -1;
	}
	return __real_rename(a, b);
}
/* r3: stat faults, only on the files under test (the identity hash of a pack
 * stats other files; those are not the subject here) */
static bool stat_subject(const char* path) {
	return path && (strstr(path, "menu-background") || strstr(path, "ops_writer")
					|| strstr(path, "rec_"));
}
#ifdef _WIN32
int __real_stat64i32(const char*, void*);
int __wrap_stat64i32(const char* path, void* st) {
	if(stat_subject(path) && op_fault(FS_STAT)) {
		errno = EIO;
		return -1;
	}
	return __real_stat64i32(path, st);
}
#else
int __real_stat(const char*, void*);
int __wrap_stat(const char* path, void* st) {
	if(stat_subject(path) && op_fault(FS_STAT)) {
		errno = EIO;
		return -1;
	}
	return __real_stat(path, st);
}
#endif
int __real_remove(const char*);
int __wrap_remove(const char* a) {
	if(op_fault(FS_REMOVE)) {
		errno = EACCES;
		return -1;
	}
	return __real_remove(a);
}
int __real_fflush(FILE*);
int __wrap_fflush(FILE* f) {
	if(is_wfile(f, false) && op_fault(FS_FFLUSH)) {
		errno = ENOSPC;
		return EOF;
	}
	return __real_fflush(f);
}
int __real_fclose(FILE*);
int __wrap_fclose(FILE* f) {
	bool w = is_wfile(f, true);
	int r = __real_fclose(f);
	if(w && op_fault(FS_FCLOSE)) {
		errno = ENOSPC;
		return EOF;
	}
	return r;
}

FILE* __wrap_fopen(const char* path, const char* mode) {
	FILE* f = __real_fopen(path, mode);
	if(f && mode[0] == 'w')
		for(int i = 0; i < 16; i++)
			if(!s_wfiles[i]) {
				s_wfiles[i] = f;
				break;
			}
	size_t n = strlen(path);
	if(f && s_short_tmp && mode[0] == 'w' && n > 4 && !strcmp(path + n - 4, ".tmp"))
		s_tmp_file = f;
	return f;
}
size_t __wrap_fwrite(const void* p, size_t sz, size_t n, FILE* f) {
	if(f && f == s_tmp_file) {
		s_tmp_file = NULL;
		s_short_tmp = false;
		errno = ENOSPC;
		return n / 2;
	}
	return __real_fwrite(p, sz, n, f);
}

/* ---- helpers --------------------------------------------------------------- */
static uint8_t* slurp(const char* path, size_t* n) {
	*n = 0;
	FILE* f = fopen(path, "rb");
	if(!f)
		return NULL;
	/* r3 (Astra r2): fail closed -- a seek/tell error, a short read or a
	 * stream error is NULL, never a partial buffer */
	long len = -1;
	if(fseek(f, 0, SEEK_END) == 0)
		len = ftell(f);
	if(len < 0 || fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return NULL;
	}
	uint8_t* b = malloc((size_t)len + 1);
	size_t got = b ? fread(b, 1, (size_t)len, f) : 0;
	bool bad = !b || got != (size_t)len || ferror(f);
	fclose(f);
	if(bad) {
		free(b);
		return NULL;
	}
	*n = got;
	return b;
}
static bool same_bytes(const char* path, const uint8_t* d, size_t n) {
	size_t m = 0;
	uint8_t* b = slurp(path, &m);
	bool same = b && m == n && memcmp(b, d, n) == 0;
	free(b);
	return same;
}
static bool exists(const char* path) {
	struct stat st;
	return stat(path, &st) == 0;
}
/* 0: decodes to want; 1: decodes to something else; 2: does not decode */
static int decodes_to(const char* path, const uint8_t* want, unsigned w, unsigned h) {
	unsigned char* img = NULL;
	unsigned dw, dh;
	if(lodepng_decode32_file(&img, &dw, &dh, path)) {
		free(img);
		return 2;
	}
	int r = dw == w && dh == h && !memcmp(img, want, (size_t)w * h * 4) ? 0 : 1;
	free(img);
	return r;
}

#define W 1024
#define H 576
static uint8_t img_a[W * H * 4], img_b[W * H * 4];
static void fill(uint8_t* p, unsigned seed) {
	uint32_t x = seed * 2654435761u + 1u;
	for(size_t i = 0; i < (size_t)W * H; i++) {
		x ^= x << 13; x ^= x >> 17; x ^= x << 5;
		p[i * 4 + 0] = (uint8_t)(i * 7 + seed); /* smooth + noise: real-ish */
		p[i * 4 + 1] = (uint8_t)(x & 0x0f) + (uint8_t)(i >> 7);
		p[i * 4 + 2] = (uint8_t)(seed * 31 + (x >> 28));
		p[i * 4 + 3] = 255;
	}
}

/* every k in 1..150, then ~150 evenly spaced, then the last */
static long next_k(long k, long total) {
	long stride = total > 300 ? (total - 150) / 150 : 1;
	if(k < 150)
		return k + 1;
	if(k == total)
		return total + 1;
	return k + stride > total ? total : k + stride;
}

/* ---- 1. backdrop publish ---------------------------------------------------- */
static void test_backdrop(const char* root) {
	char pack[256], png[320], id[320], ptmp[330], itmp[330];
	snprintf(pack, sizeof(pack), "%s/plain", root);
	assert(MKDIR(pack) == 0);
	snprintf(png, sizeof(png), "%s/.cavewii/backdrop/menu-background.png", pack);
	snprintf(id, sizeof(id), "%s/.cavewii/backdrop/menu-background.id", pack);
	snprintf(ptmp, sizeof(ptmp), "%s.tmp", png);
	snprintf(itmp, sizeof(itmp), "%s.tmp", id);
	tex_set_load_service(NULL, NULL); /* the in-memory encode path */
	CHECK(tex_backdrop_publish(pack, img_a, W, H) == 0);
	size_t old_n = 0, old_id_n = 0;
	uint8_t* old = slurp(png, &old_n);
	uint8_t* old_id = slurp(id, &old_id_n);
	CHECK(old && old_id && decodes_to(png, img_a, W, H) == 0);
	/* allocations one publish makes */
	s_count = 0;
	s_fail_at = 0;
	s_armed = true;
	CHECK(tex_backdrop_publish(pack, img_b, W, H) == 0);
	s_armed = false;
	long total = s_count;
	CHECK(decodes_to(png, img_b, W, H) == 0);
	long runs = 0, refused = 0, published = 0;
	for(long k = 1; k <= total; k = next_k(k, total)) {
		/* restore the old pair (image a) */
		FILE* f = fopen(png, "wb"); fwrite(old, 1, old_n, f); fclose(f);
		f = fopen(id, "wb"); fwrite(old_id, 1, old_id_n, f); fclose(f);
		s_count = 0;
		s_fail_at = k;
		s_fired = false;
		s_armed = true;
		int r = tex_backdrop_publish(pack, img_b, W, H);
		s_armed = false;
		runs++;
		bool ok;
		if(r == 0) {
			published++;
			ok = decodes_to(png, img_b, W, H) == 0;
			if(!ok)
				fprintf(stderr, "backdrop: fault %ld of %ld: PUBLISHED but the "
						"file %s\n", k, total,
						decodes_to(png, img_b, W, H) == 2 ? "does not decode"
														  : "has other pixels");
		} else {
			refused++;
			ok = same_bytes(png, old, old_n) && same_bytes(id, old_id, old_id_n)
				&& !exists(ptmp) && !exists(itmp);
			if(!ok)
				fprintf(stderr, "backdrop: fault %ld of %ld: refused (%d) but the "
						"old pair changed or a temp is left\n", k, total, r);
		}
		if(!ok) {
			failures++;
			break;
		}
	}
	printf("BACKDROP: %ld of the publish's %ld allocations faulted: %ld refused "
		   "with the old pair byte-identical, %ld published exactly\n",
		   runs, total, refused, published);
	CHECK(runs > 0 && refused > 0);
	free(old);
	free(old_id);
}

/* ---- 2./3. a file writer over an existing file ------------------------------ */
typedef bool (*writer_fn)(const char* path, const uint8_t* rgba, unsigned w, unsigned h);
static bool via_png_write(const char* path, const uint8_t* rgba, unsigned w, unsigned h) {
	return png_write_rgba8_file(path, rgba, w, h, NULL);
}
static bool via_lodepng(const char* path, const uint8_t* rgba, unsigned w, unsigned h) {
	return lodepng_encode32_file(path, rgba, w, h) == 0;
}

/* returns the number of bad outcomes (damaged new file / clobbered old) */
static long sweep_writer(const char* root, const char* name, writer_fn fn,
						 bool report) {
	char path[300], tmp[310];
	snprintf(path, sizeof(path), "%s/%s.png", root, name);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	unsigned w = 640, h = 480; /* a screenshot */
	CHECK(fn(path, img_a, w, h));
	size_t old_n = 0;
	uint8_t* old = slurp(path, &old_n);
	s_count = 0;
	s_fail_at = 0;
	s_armed = true;
	CHECK(fn(path, img_b, w, h));
	s_armed = false;
	long total = s_count, runs = 0, bad = 0, failed = 0, written = 0;
	for(long k = 1; k <= total; k = next_k(k, total)) {
		FILE* f = fopen(path, "wb"); fwrite(old, 1, old_n, f); fclose(f);
		remove(tmp);
		s_count = 0;
		s_fail_at = k;
		s_armed = true;
		bool ok_write = fn(path, img_b, w, h);
		s_armed = false;
		runs++;
		bool good;
		if(ok_write) {
			written++;
			good = decodes_to(path, img_b, w, h) == 0;
		} else {
			failed++;
			good = same_bytes(path, old, old_n) && !exists(tmp);
		}
		if(!good) {
			bad++;
			if(report && bad <= 3)
				fprintf(stderr, "%s: fault %ld of %ld: %s\n", name, k, total,
						ok_write ? "reported success, the file is damaged"
								 : "reported failure, the old file was clobbered");
		}
	}
	printf("%s: %ld of %ld allocations faulted: %ld wrote the new PNG exactly or "
		   "failed cleanly, %ld BAD (damaged or old file clobbered); %ld written, "
		   "%ld failed\n", name, runs, total, runs - bad, bad, written, failed);
	/* a short write to the temp: the old file stays */
	FILE* f = fopen(path, "wb"); fwrite(old, 1, old_n, f); fclose(f);
	s_short_tmp = true;
	bool r = fn(path, img_b, w, h);
	bool short_ok = !r && same_bytes(path, old, old_n) && !exists(tmp);
	s_short_tmp = false;
	s_tmp_file = NULL;
	free(old);
	if(report)
		CHECK(short_ok);
	return bad;
}

/* ---- 5. (round 2) file-operation faults over EXISTING destinations --------- */
static void put_bytes(const char* path, const uint8_t* d, size_t n) {
	FILE* f = fopen(path, "wb");
	assert(f && fwrite(d, 1, n, f) == n);
	fclose(f);
}
static void drop(const char* path) {
	remove(path);
}

/* r3: one replace of the screenshot writer with the k-th op of kind `kind`
 * failing. Backups are NOT wiped between runs (a leftover .bak must be
 * settled by the code itself). Invariants: no .tmp ever; on failure the
 * destination is byte-identical and a .bak, if any, holds the original
 * (an older copy); on success the destination is the new PNG and a .bak
 * remains only when the fault was its own removal. */
static void ops_writer(const char* root) {
	char path[300], tmp[310], bak[310];
	snprintf(path, sizeof(path), "%s/ops_writer.png", root);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	snprintf(bak, sizeof(bak), "%s.bak", path);
	unsigned w = 640, h = 480;
	CHECK(png_write_rgba8_file(path, img_a, w, h, NULL));
	size_t on = 0;
	uint8_t* orig = slurp(path, &on);
	memset(s_op_count, 0, sizeof(s_op_count));
	s_op_kind = -1;
	s_ops_armed = true;
	CHECK(png_write_rgba8_file(path, img_b, w, h, NULL));
	s_ops_armed = false;
	long total[FS_COUNT];
	memcpy(total, s_op_count, sizeof(total));
	long runs = 0, kept = 0, replaced = 0;
	for(int k = 0; k < FS_COUNT; k++)
		for(long at = 1; at <= total[k]; at++) {
			if(!same_bytes(path, orig, on)) { /* back to the original: via the */
				drop(tmp);                     /* writer itself, never a wipe */
				CHECK(png_write_rgba8_file(path, img_a, w, h, NULL));
			}
			memset(s_op_count, 0, sizeof(s_op_count));
			s_op_kind = k;
			s_op_at = at;
			s_op_fired = false;
			s_ops_armed = true;
			bool r = png_write_rgba8_file(path, img_b, w, h, NULL);
			s_ops_armed = false;
			s_op_kind = -1;
			runs++;
			bool bak_ok = !exists(bak) || same_bytes(bak, orig, on);
			bool ok = s_op_fired && !exists(tmp);
			if(r) {
				replaced++;
				ok = ok && decodes_to(path, img_b, w, h) == 0
					&& (!exists(bak) || (k == FS_REMOVE && bak_ok));
			} else {
				kept++;
				ok = ok && same_bytes(path, orig, on) && bak_ok;
			}
			if(!ok) {
				fprintf(stderr, "writer: %s fault %ld of %ld: returned %d; original "
						"%s, tmp %d, bak %d (%s)\n", k_fs_name[k], at, total[k], (int)r,
						same_bytes(path, orig, on) ? "kept" : "LOST/CHANGED",
						(int)exists(tmp), (int)exists(bak), bak_ok ? "older copy" : "WRONG");
				failures++;
			}
		}
	printf("WRITER OPS: rename %ld, remove %ld, fflush %ld, fclose %ld, stat %ld "
		   "calls per replace, each faulted (%ld runs, backups kept between runs): "
		   "%ld failed with the original byte-identical, %ld replaced exactly\n",
		   total[FS_RENAME], total[FS_REMOVE], total[FS_FFLUSH], total[FS_FCLOSE],
		   total[FS_STAT], runs, kept, replaced);
	CHECK(total[FS_RENAME] >= 2 && total[FS_STAT] >= 2);
	free(orig);
	drop(bak);
}

/* r3: the writer's recovery states */
static void recovery_writer(const char* root) {
	char path[300], bak[310], tmp[310];
	unsigned w = 64, h = 64;
	size_t an = 0, bn = 0;
	/* reference bytes of A and B at this size */
	snprintf(path, sizeof(path), "%s/rec_ref.png", root);
	CHECK(png_write_rgba8_file(path, img_a, w, h, NULL));
	uint8_t* A = slurp(path, &an);
	drop(path);
	CHECK(png_write_rgba8_file(path, img_b, w, h, NULL));
	uint8_t* B = slurp(path, &bn);
	drop(path);
	snprintf(path, sizeof(path), "%s/rec_case.png", root);
	snprintf(bak, sizeof(bak), "%s.bak", path);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	/* a) stale .bak (A) beside a newer destination (B): the .bak is dropped,
	 * never renamed over B; the replace (A again) lands */
	put_bytes(path, B, bn);
	put_bytes(bak, A, an);
	CHECK(png_write_rgba8_file(path, img_a, w, h, NULL));
	CHECK(same_bytes(path, A, an) && !exists(bak) && !exists(tmp));
	/* a') the same, but the replace itself fails at its rename-in: the newer
	 * destination B stays (the stale .bak is never put over it) */
	put_bytes(path, B, bn);
	put_bytes(bak, A, an);
	memset(s_op_count, 0, sizeof(s_op_count));
	s_op_kind = FS_RENAME;
	s_op_at = 2; /* 1 = B aside, 2 = tmp in */
	s_ops_armed = true;
	bool r = png_write_rgba8_file(path, img_a, w, h, NULL);
	s_ops_armed = false;
	s_op_kind = -1;
	CHECK(!r && same_bytes(path, B, bn) && !exists(tmp));
	CHECK(!exists(bak) || same_bytes(bak, B, bn) || same_bytes(bak, A, an));
	drop(bak);
	/* b) .bak only (interrupted swap: the destination is missing): the .bak
	 * is the original and comes back, then the replace lands */
	drop(path);
	put_bytes(bak, A, an);
	CHECK(png_write_rgba8_file(path, img_b, w, h, NULL));
	CHECK(same_bytes(path, B, bn) && !exists(bak) && !exists(tmp));
	/* b') .bak only and the replace fails: the original is back in place */
	drop(path);
	put_bytes(bak, A, an);
	memset(s_op_count, 0, sizeof(s_op_count));
	s_op_kind = FS_RENAME;
	s_op_at = 3; /* 1 = .bak back, 2 = aside, 3 = tmp in */
	s_ops_armed = true;
	r = png_write_rgba8_file(path, img_b, w, h, NULL);
	s_ops_armed = false;
	s_op_kind = -1;
	CHECK(!r && same_bytes(path, A, an) && !exists(tmp));
	drop(bak);
	/* c) probe failure: cannot tell whether the .bak / destination exist ->
	 * nothing is touched */
	for(long at = 1; at <= 2; at++) {
		put_bytes(path, B, bn);
		put_bytes(bak, A, an);
		memset(s_op_count, 0, sizeof(s_op_count));
		s_op_kind = FS_STAT;
		s_op_at = at;
		s_ops_armed = true;
		r = png_write_rgba8_file(path, img_a, w, h, NULL);
		s_ops_armed = false;
		s_op_kind = -1;
		CHECK(!r && same_bytes(path, B, bn) && same_bytes(bak, A, an) && !exists(tmp));
	}
	drop(bak);
	/* d) round 4, a real double fault: the rename-in fails AND putting the
	 * original back fails. The original is then only in the .bak (never
	 * deleted, no .tmp); the next write, failing or not, brings it back
	 * before doing anything else. */
	for(int next_fails = 0; next_fails < 2; next_fails++) {
		put_bytes(path, A, an);
		ops_arm(FS_RENAME, 2, FS_RENAME, 1); /* 2 = tmp in, then the .bak back */
		r = png_write_rgba8_file(path, img_b, w, h, NULL);
		ops_disarm();
		CHECK(!r && s_op2_fired && !exists(path) && same_bytes(bak, A, an)
			  && !exists(tmp));
		if(next_fails)
			ops_arm(FS_RENAME, 3, -1, 0); /* 1 = .bak back, 2 = aside, 3 = tmp in */
		r = png_write_rgba8_file(path, img_b, w, h, NULL);
		ops_disarm();
		CHECK(r == !next_fails && !exists(bak) && !exists(tmp)
			  && (next_fails ? same_bytes(path, A, an) : same_bytes(path, B, bn)));
	}
	drop(path);
	printf("WRITER RECOVERY: stale .bak + newer file, .bak only, each with the "
		   "replace succeeding and failing, probe failure x2, double fault "
		   "(rename-in + restore) x2 -> correct\n");
	free(A);
	free(B);
}

/* the backdrop publish replacing an existing PNG + .id pair, every op */
static void ops_backdrop(const char* root) {
	char pack[256], png[320], id[320], pt[330], it[330], pb[330], ib[330];
	snprintf(pack, sizeof(pack), "%s/opspack", root);
	assert(MKDIR(pack) == 0);
	snprintf(png, sizeof(png), "%s/.cavewii/backdrop/menu-background.png", pack);
	snprintf(id, sizeof(id), "%s/.cavewii/backdrop/menu-background.id", pack);
	snprintf(pt, sizeof(pt), "%s.tmp", png);
	snprintf(it, sizeof(it), "%s.tmp", id);
	snprintf(pb, sizeof(pb), "%s.bak", png);
	snprintf(ib, sizeof(ib), "%s.bak", id);
	tex_set_load_service(NULL, NULL);
	CHECK(tex_backdrop_publish(pack, img_a, W, H) == 0);
	size_t pn = 0, in = 0;
	uint8_t* opng = slurp(png, &pn);
	uint8_t* oid = slurp(id, &in);
	memset(s_op_count, 0, sizeof(s_op_count));
	s_op_kind = -1;
	s_ops_armed = true;
	CHECK(tex_backdrop_publish(pack, img_b, W, H) == 0);
	s_ops_armed = false;
	long total[FS_COUNT];
	memcpy(total, s_op_count, sizeof(total));
	long runs = 0, kept = 0, replaced = 0;
	for(int k = 0; k < FS_COUNT; k++)
		for(long at = 1; at <= total[k]; at++) {
			if(!same_bytes(png, opng, pn) || !same_bytes(id, oid, in))
				CHECK(tex_backdrop_publish(pack, img_a, W, H) == 0); /* no wipe */
			CHECK(same_bytes(png, opng, pn) && same_bytes(id, oid, in));
			memset(s_op_count, 0, sizeof(s_op_count));
			s_op_kind = k;
			s_op_at = at;
			s_op_fired = false;
			s_ops_armed = true;
			int r = tex_backdrop_publish(pack, img_b, W, H);
			s_ops_armed = false;
			s_op_kind = -1;
			runs++;
			bool baks_old = (!exists(pb) || same_bytes(pb, opng, pn))
				&& (!exists(ib) || same_bytes(ib, oid, in));
			bool ok = s_op_fired && !exists(pt) && !exists(it);
			if(r == 0) {
				replaced++;
				ok = ok && decodes_to(png, img_b, W, H) == 0 && exists(id)
					&& tex_backdrop_state_of(pack) == 2 /* CACHED */
					&& ((!exists(pb) && !exists(ib)) || (k == FS_REMOVE && baks_old));
			} else {
				kept++;
				ok = ok && same_bytes(png, opng, pn) && same_bytes(id, oid, in)
					&& baks_old;
			}
			if(!ok) {
				fprintf(stderr, "backdrop: %s fault %ld of %ld: result %d; old png "
						"%s, old id %s, tmp %d/%d, bak %d/%d\n", k_fs_name[k], at,
						total[k], r, same_bytes(png, opng, pn) ? "kept" : "LOST/CHANGED",
						same_bytes(id, oid, in) ? "kept" : "LOST/CHANGED",
						(int)exists(pt), (int)exists(it), (int)exists(pb), (int)exists(ib));
				failures++;
			}
		}
	printf("BACKDROP OPS: rename %ld, remove %ld, fflush %ld, fclose %ld, stat %ld "
		   "calls per publish, each faulted (%ld runs, backups kept between runs): "
		   "%ld refused with the old pair byte-identical, %ld published exactly\n",
		   total[FS_RENAME], total[FS_REMOVE], total[FS_FFLUSH], total[FS_FCLOSE],
		   total[FS_STAT], runs, kept, replaced);
	CHECK(total[FS_RENAME] >= 4 && total[FS_STAT] >= 2);
	free(opng);
	free(oid);
}

/* r3: a commit interrupted after EVERY step (power cut, nothing cleaned),
 * then a later publish that FAILS at each rename, or each probe: the pair
 * on the card is always exactly the old pair (cut before the new .id went
 * in) or exactly the new one (cut after) -- never a new PNG with an old
 * .id -- and it is a valid cache. */
static void interrupt_then_fail(const char* root) {
	char pack[256], png[320], id[320], pt[330], it[330];
	snprintf(pack, sizeof(pack), "%s/cutpack", root);
	assert(MKDIR(pack) == 0);
	snprintf(png, sizeof(png), "%s/.cavewii/backdrop/menu-background.png", pack);
	snprintf(id, sizeof(id), "%s/.cavewii/backdrop/menu-background.id", pack);
	snprintf(pt, sizeof(pt), "%s.tmp", png);
	snprintf(it, sizeof(it), "%s.tmp", id);
	tex_set_load_service(NULL, NULL);
	/* the two pairs' bytes */
	CHECK(tex_backdrop_publish(pack, img_b, W, H) == 0);
	size_t bpn = 0, bin = 0, apn = 0, ain = 0;
	uint8_t* bpng = slurp(png, &bpn);
	uint8_t* bid = slurp(id, &bin);
	CHECK(tex_backdrop_publish(pack, img_a, W, H) == 0);
	uint8_t* apng = slurp(png, &apn);
	uint8_t* aid = slurp(id, &ain);
	static const unsigned steps[] = {1, 2, 5, 3, 4, 6, 7};
	long cases = 0;
	for(size_t si = 0; si < sizeof(steps) / sizeof(steps[0]); si++) {
		unsigned step = steps[si];
		bool want_new = step >= 6; /* the new .id is in from step 6 on */
		for(int kind = 0; kind < 2; kind++) {
			int fk = kind ? FS_STAT : FS_RENAME;
			for(long at = 1;; at++) {
				/* old pair A complete, then B cut after `step` */
				CHECK(tex_backdrop_publish(pack, img_a, W, H) == 0);
				tex_backdrop_test_stop_after(step);
				CHECK(tex_backdrop_publish(pack, img_b, W, H) == 0);
				tex_backdrop_test_stop_after(0);
				/* the next publish (a third image) fails at op `at` */
				memset(s_op_count, 0, sizeof(s_op_count));
				s_op_kind = fk;
				s_op_at = at;
				s_op_fired = false;
				s_ops_armed = true;
				static uint8_t img_c[W * H * 4];
				memcpy(img_c, img_b, sizeof(img_c));
				img_c[0] ^= 0xff;
				int r = tex_backdrop_publish(pack, img_c, W, H);
				s_ops_armed = false;
				s_op_kind = -1;
				if(!s_op_fired) { /* past the last op: it published */
					CHECK(r == 0 && decodes_to(png, img_c, W, H) == 0);
					break;
				}
				cases++;
				bool is_a = same_bytes(png, apng, apn) && same_bytes(id, aid, ain);
				bool is_b = same_bytes(png, bpng, bpn) && same_bytes(id, bid, bin);
				bool is_c = decodes_to(png, img_c, W, H) == 0 && r == 0;
				/* never a new PNG with an old .id (or the reverse) */
				bool mixed = (same_bytes(png, bpng, bpn) && same_bytes(id, aid, ain))
					|| (same_bytes(png, apng, apn) && same_bytes(id, bid, bin));
				bool ok = !mixed;
				if(ok && is_c)
					ok = !exists(pt) && !exists(it) && tex_backdrop_state_of(pack) == 2;
				else if(ok && (want_new ? is_b : is_a))
					/* the right pair, valid. A probe failure stops before any
					 * cleanup, so the .tmp files a cut at step 1/2 left are
					 * still there (garbage the next publish overwrites); a
					 * failure from the commit itself removes its temps. */
					ok = tex_backdrop_state_of(pack) == 2
						&& (fk == FS_STAT || (!exists(pt) && !exists(it)));
				else if(ok) {
					/* the fault stopped the settle part-way and it reported
					 * failure, leaving the cut state (not mixed): the NEXT
					 * clean publish must settle it and land */
					ok = r != 0 && tex_backdrop_publish(pack, img_c, W, H) == 0
						&& decodes_to(png, img_c, W, H) == 0
						&& tex_backdrop_state_of(pack) == 2
						&& !exists(pt) && !exists(it);
				}
				if(!ok) {
					fprintf(stderr, "cut after step %u, then %s fault %ld: result "
							"%d; pair is %s\n", step, k_fs_name[fk], at, r,
							is_a ? "the old pair" : is_b ? "the new pair"
							: "MIXED / damaged");
					failures++;
				}
				if(at > 40) {
					fprintf(stderr, "cut %u: no end to the fault sweep\n", step);
					failures++;
					break;
				}
			}
		}
	}
	printf("CUT THEN FAIL: a commit cut after each of 7 steps, then a publish "
		   "failing at every rename and every probe (%ld cases): the pair is "
		   "always exactly the old pair (cut before the new .id) or the new one "
		   "(after), and a valid cache\n", cases);
	CHECK(cases > 7);
	free(apng); free(aid); free(bpng); free(bid);
}

/* ---- 6. (round 4, Fable) the backdrop pair: double faults and every state ---- */
enum { BD_OP_ALLOC = 0, BD_R_ALLOC = 3, BD_R_RENAME = 8, BD_CACHED = 2 };
struct bdf {
	char pack[256], png[320], id[320], pt[330], it[330], pb[330], ib[330];
};
static void bdf_init(struct bdf* f, const char* root, const char* name) {
	snprintf(f->pack, sizeof(f->pack), "%s/%s", root, name);
	assert(MKDIR(f->pack) == 0);
	snprintf(f->png, sizeof(f->png), "%s/.cavewii/backdrop/menu-background.png", f->pack);
	snprintf(f->id, sizeof(f->id), "%s/.cavewii/backdrop/menu-background.id", f->pack);
	snprintf(f->pt, sizeof(f->pt), "%s.tmp", f->png);
	snprintf(f->it, sizeof(f->it), "%s.tmp", f->id);
	snprintf(f->pb, sizeof(f->pb), "%s.bak", f->png);
	snprintf(f->ib, sizeof(f->ib), "%s.bak", f->id);
	tex_set_load_service(NULL, NULL);
}
/* A publish that runs the settle of leftovers and is then refused before it
 * writes anything (its encode allocation is failed): "the next publish", with
 * nothing but the recovery. BD_R_ALLOC = the settle finished, BD_R_RENAME =
 * the settle itself gave up. */
static int settle_only(const char* pack) {
	tex_backdrop_test_fail(BD_OP_ALLOC, 1);
	int r = tex_backdrop_publish(pack, img_a, W, H);
	tex_backdrop_test_fail(BD_OP_ALLOC, 0);
	return r;
}
struct blob {
	uint8_t* d;
	size_t n;
};
static bool is_blob(const char* path, const struct blob* b) {
	return same_bytes(path, b->d, b->n);
}
static void set_blob(const char* path, const struct blob* b) {
	drop(path);
	if(b)
		put_bytes(path, b->d, b->n);
}
static bool file_is(const char* path, const struct blob* b) {
	return b ? is_blob(path, b) : !exists(path);
}

/* 6a. bd_settle_pair over EVERY on-disk state: PNG and .id each absent / old
 * / new, .png.bak and .id.bak each absent / old (36 states; a .bak only ever
 * holds an old file). The settle must give
 *   no .bak                 -> nothing changes
 *   PNG and .id both there  -> the pair in place is complete: .bak dropped
 *   otherwise               -> every .bak comes back to its name (a file in
 *                              its way is the uncommitted new one); a file
 *                              with no .bak is never touched
 * and, with each of its stat / remove / rename calls failed in turn (= a
 * power cut before that call): it reports failure, an old file that has a
 * .bak is still on the card, the old .id is never back before the old PNG,
 * and a second, clean settle ends in the same state as an unfaulted one.
 * The contents are short stand-ins: the settle never reads a file. */
static void settle_table(const char* root) {
	struct bdf f;
	bdf_init(&f, root, "statepack");
	CHECK(settle_only(f.pack) == BD_R_ALLOC); /* makes the folders */
	static uint8_t t_op[] = "old PNG", t_np[] = "new PNG!", t_oi[] = "old id",
				   t_ni[] = "new id!";
	const struct blob png_of[3] = {{NULL, 0}, {t_op, sizeof(t_op)}, {t_np, sizeof(t_np)}};
	const struct blob id_of[3] = {{NULL, 0}, {t_oi, sizeof(t_oi)}, {t_ni, sizeof(t_ni)}};
#define SET_STATE()                                                            \
	do {                                                                       \
		set_blob(f.png, p ? &png_of[p] : NULL);                                \
		set_blob(f.id, i ? &id_of[i] : NULL);                                  \
		set_blob(f.pb, pb ? &png_of[1] : NULL);                                \
		set_blob(f.ib, ib ? &id_of[1] : NULL);                                 \
	} while(0)
	long states = 0, cases = 0;
	for(int p = 0; p < 3; p++)
	for(int i = 0; i < 3; i++)
	for(int pb = 0; pb < 2; pb++)
	for(int ib = 0; ib < 2; ib++) {
		bool restore = (pb || ib) && !(p && i);
		int ep = restore && pb ? 1 : p, ei = restore && ib ? 1 : i;
		states++;
		SET_STATE();
		int r = settle_only(f.pack);
		bool ok = r == BD_R_ALLOC && file_is(f.png, ep ? &png_of[ep] : NULL)
			&& file_is(f.id, ei ? &id_of[ei] : NULL) && !exists(f.pb) && !exists(f.ib);
		if(!ok) {
			fprintf(stderr, "settle: state png %d id %d png.bak %d id.bak %d (0 "
					"absent, 1 old, 2 new): result %d; want png %d id %d and no "
					".bak; got png %s, id %s, png.bak %d, id.bak %d\n", p, i, pb, ib,
					r, ep, ei, !exists(f.png) ? "absent" : is_blob(f.png, &png_of[1])
					? "old" : "new", !exists(f.id) ? "absent"
					: is_blob(f.id, &id_of[1]) ? "old" : "new",
					(int)exists(f.pb), (int)exists(f.ib));
			failures++;
		}
		static const int kinds[3] = {FS_STAT, FS_REMOVE, FS_RENAME};
		for(int ki = 0; ki < 3; ki++)
			for(long at = 1;; at++) {
				SET_STATE();
				ops_arm(kinds[ki], at, -1, 0);
				r = settle_only(f.pack);
				ops_disarm();
				if(!s_op_fired)
					break;
				cases++;
				ok = r == BD_R_RENAME;
				if(restore && pb) /* the old PNG is still somewhere */
					ok = ok && (is_blob(f.png, &png_of[1]) || is_blob(f.pb, &png_of[1]));
				if(restore && ib)
					ok = ok && (is_blob(f.id, &id_of[1]) || is_blob(f.ib, &id_of[1]));
				/* the .id returns only after the PNG (i == 1: an old .id was
				 * in place from the start, beside its own .bak) */
				if(restore && ib && pb && i != 1)
					ok = ok && (!is_blob(f.id, &id_of[1]) || is_blob(f.png, &png_of[1]));
				if(!restore) /* a complete pair in place is never touched */
					ok = ok && file_is(f.png, p ? &png_of[p] : NULL)
						&& file_is(f.id, i ? &id_of[i] : NULL);
				ok = ok && settle_only(f.pack) == BD_R_ALLOC
					&& file_is(f.png, ep ? &png_of[ep] : NULL)
					&& file_is(f.id, ei ? &id_of[ei] : NULL) && !exists(f.pb)
					&& !exists(f.ib);
				if(!ok) {
					fprintf(stderr, "settle: state png %d id %d png.bak %d id.bak "
							"%d, %s fault %ld: result %d, an old file was lost or "
							"the second settle did not end at png %d id %d\n", p, i,
							pb, ib, k_fs_name[kinds[ki]], at, r, ep, ei);
					failures++;
				}
				if(at > 20) {
					failures++;
					break;
				}
			}
	}
#undef SET_STATE
	drop(f.png); drop(f.id); drop(f.pb); drop(f.ib);
	printf("SETTLE TABLE: %ld on-disk states (PNG, .id: absent/old/new; "
		   ".png.bak, .id.bak: absent/old) settled as specified, and %ld cases "
		   "with one stat/remove/rename of the settle failed: no old file lost, "
		   "the .id never back before the PNG, a second settle ends the same\n",
		   states, cases);
	CHECK(states == 36 && cases > 36);
}

/* 6b. Two faults in ONE publish over an existing pair: every stat / remove /
 * rename call fails in turn, and then every later stat / remove / rename
 * call fails in turn. Astra r3's case is one of them (the new .id fails to go
 * in, then the old PNG fails to come back) and is counted by name.
 * After the two faults: the old PNG and the old .id are both still on the
 * card (in place or as .bak), the old .id is never in place without the old
 * PNG, never a new PNG beside the old .id. The next publish's settle alone
 * then gives exactly the old pair (or exactly the new one if the publish had
 * reported success), a valid cache, no .bak. */
static void double_fault(const char* root) {
	struct bdf f;
	bdf_init(&f, root, "twofault");
	CHECK(tex_backdrop_publish(f.pack, img_b, W, H) == 0);
	struct blob bp, bi, ap, ai;
	bp.d = slurp(f.png, &bp.n);
	bi.d = slurp(f.id, &bi.n);
	CHECK(tex_backdrop_publish(f.pack, img_a, W, H) == 0);
	ap.d = slurp(f.png, &ap.n);
	ai.d = slurp(f.id, &ai.n);
	static const int kinds[3] = {FS_RENAME, FS_REMOVE, FS_STAT};
	long cases = 0, astra_r3 = 0;
	for(int k1 = 0; k1 < 3; k1++)
	for(long at1 = 1;; at1++) {
		bool first_fired = true;
		for(int k2 = 0; k2 < 3 && first_fired; k2++)
		for(long at2 = 1;; at2++) {
			if(!is_blob(f.png, &ap) || !is_blob(f.id, &ai) || exists(f.pb)
			   || exists(f.ib)) {
				CHECK(tex_backdrop_publish(f.pack, img_a, W, H) == 0); /* no wipe */
				CHECK(is_blob(f.png, &ap) && is_blob(f.id, &ai));
			}
			ops_arm(kinds[k1], at1, kinds[k2], at2);
			int r = tex_backdrop_publish(f.pack, img_b, W, H);
			ops_disarm();
			first_fired = s_op_fired;
			if(!s_op2_fired)
				break;
			cases++;
			/* renames of a publish: 1 .id aside, 2 PNG aside, 3 new PNG in,
			 * 4 new .id in; the first rename after that is the old PNG back */
			bool named = kinds[k1] == FS_RENAME && at1 == 4 && kinds[k2] == FS_RENAME
				&& at2 == 1;
			if(named)
				astra_r3++;
			bool ok;
			if(r == 0)
				ok = is_blob(f.png, &bp) && is_blob(f.id, &bi);
			else
				ok = (is_blob(f.png, &ap) || is_blob(f.pb, &ap))
					&& (is_blob(f.id, &ai) || is_blob(f.ib, &ai))
					&& (!is_blob(f.id, &ai) || is_blob(f.png, &ap))
					&& !(is_blob(f.png, &bp) && exists(f.id));
			if(named) /* this one leaves the old PNG only in the .bak */
				ok = ok && r != 0 && !exists(f.png) && is_blob(f.pb, &ap)
					&& !exists(f.id) && is_blob(f.ib, &ai);
			bool mid = ok;
			int rs = settle_only(f.pack);
			ok = ok && rs == BD_R_ALLOC && !exists(f.pb) && !exists(f.ib)
				&& tex_backdrop_state_of(f.pack) == BD_CACHED
				&& (r == 0 ? is_blob(f.png, &bp) && is_blob(f.id, &bi)
						   : is_blob(f.png, &ap) && is_blob(f.id, &ai));
			if(!ok) {
				fprintf(stderr, "two faults (%s %ld, then %s %ld)%s: publish "
						"result %d; %s; after the next publish's settle (%d): old "
						"png %s, old id %s, state %d\n", k_fs_name[kinds[k1]], at1,
						k_fs_name[kinds[k2]], at2, named ? " [Astra r3]" : "", r,
						mid ? "both old files still on the card"
							: "an old file LOST or a MIXED pair", rs,
						is_blob(f.png, &ap) ? "in place" : "NOT in place",
						is_blob(f.id, &ai) ? "in place" : "NOT in place",
						tex_backdrop_state_of(f.pack));
				failures++;
			}
			if(at2 > 30) {
				failures++;
				break;
			}
		}
		if(!first_fired)
			break;
		if(at1 > 30) {
			failures++;
			break;
		}
	}
	printf("TWO FAULTS: %ld publishes with two failed stat/remove/rename calls "
		   "each (Astra r3's 'new .id in fails, old PNG back fails': %ld): both "
		   "old files always still on the card, never an old .id without its "
		   "PNG, never mixed; the next publish's settle gives exactly the old "
		   "(or the reported new) pair\n", cases, astra_r3);
	CHECK(cases > 20 && astra_r3 == 1);
	free(bp.d); free(bi.d); free(ap.d); free(ai.d);
}

/* 6c. A publish that does not start from a pair: nothing there, a PNG with
 * no .id, a .id with no PNG. Cut after every step, then the next publish's
 * settle; and every rename failed in turn. Never a new PNG beside the old
 * .id; a lone old PNG is back, untouched, until the new .id is in. */
static void odd_starts(const char* root) {
	struct bdf f;
	bdf_init(&f, root, "oddstart");
	CHECK(tex_backdrop_publish(f.pack, img_a, W, H) == 0);
	struct blob bp, bi, ap, ai;
	ap.d = slurp(f.png, &ap.n);
	ai.d = slurp(f.id, &ai.n);
	CHECK(tex_backdrop_publish(f.pack, img_b, W, H) == 0);
	bp.d = slurp(f.png, &bp.n);
	bi.d = slurp(f.id, &bi.n);
	static const unsigned steps[] = {1, 2, 5, 3, 4, 6, 7};
	const size_t nsteps = sizeof(steps) / sizeof(steps[0]);
	static const char* const start_name[3] = {"nothing", "a PNG with no .id",
											  "a .id with no PNG"};
	long cases = 0;
	for(int start = 0; start < 3; start++)
		for(size_t si = 0;; si++) {
			/* si < 7: a cut after steps[si]; then rename faults 1, 2, ... */
			bool cut = si < nsteps;
			unsigned step = cut ? steps[si] : 0;
			long at = cut ? 0 : (long)(si - nsteps) + 1;
			drop(f.pt); drop(f.it); drop(f.pb); drop(f.ib);
			set_blob(f.png, start == 1 ? &ap : NULL);
			set_blob(f.id, start == 2 ? &ai : NULL);
			int r;
			if(cut) {
				tex_backdrop_test_stop_after(step);
				r = tex_backdrop_publish(f.pack, img_b, W, H);
				tex_backdrop_test_stop_after(0);
				CHECK(r == 0);
			} else {
				ops_arm(FS_RENAME, at, -1, 0);
				r = tex_backdrop_publish(f.pack, img_b, W, H);
				ops_disarm();
				if(!s_op_fired) {
					CHECK(r == 0 && is_blob(f.png, &bp) && is_blob(f.id, &bi));
					break;
				}
				CHECK(r != 0 && !exists(f.pt) && !exists(f.it));
			}
			cases++;
			int rs = settle_only(f.pack);
			bool committed = cut && step >= 6;
			bool new_png_alone = cut && step == 4 && is_blob(f.png, &bp);
			bool ok = rs == BD_R_ALLOC && !exists(f.pb) && !exists(f.ib)
				&& !(is_blob(f.png, &bp) && is_blob(f.id, &ai)); /* never mixed */
			if(committed)
				ok = ok && is_blob(f.png, &bp) && is_blob(f.id, &bi);
			else if(start == 1) /* the lone old PNG is back, still with no .id */
				ok = ok && is_blob(f.png, &ap) && !exists(f.id);
			else if(start == 0) /* nothing was there: no .id; a cut may leave the new PNG */
				ok = ok && !exists(f.id) && (!exists(f.png) || new_png_alone);
			else if(cut && step <= 2) /* before the commit: the stray .id untouched */
				ok = ok && is_blob(f.id, &ai) && !exists(f.png);
			else /* the stray .id is gone; never beside the new PNG */
				ok = ok && !exists(f.id) && (!exists(f.png) || new_png_alone);
			/* and the next clean publish lands */
			ok = ok && tex_backdrop_publish(f.pack, img_b, W, H) == 0
				&& is_blob(f.png, &bp) && is_blob(f.id, &bi) && !exists(f.pb)
				&& !exists(f.ib) && !exists(f.pt) && !exists(f.it)
				&& tex_backdrop_state_of(f.pack) == BD_CACHED;
			if(!ok) {
				fprintf(stderr, "start with %s, %s %ld: publish %d, settle %d: "
						"wrong files (a new PNG beside the old .id, a lost lone "
						"PNG, or a leftover)\n", start_name[start],
						cut ? "cut after step" : "rename fault", cut ? (long)step : at,
						r, rs);
				failures++;
			}
			if(si > 40) {
				failures++;
				break;
			}
		}
	printf("ODD STARTS: publish over nothing / a PNG with no .id / a .id with no "
		   "PNG, cut after each of 7 steps and with each rename failed (%ld "
		   "cases): never a new PNG beside the old .id, a lone old PNG kept "
		   "until the new pair is complete, the next publish lands\n", cases);
	CHECK(cases >= 21);
	free(bp.d); free(bi.d); free(ap.d); free(ai.d);
}

/* ---- 4. source gate ---------------------------------------------------------- */
static int gate_dir(const char* repo, const char* rel) {
	char dir[600];
	snprintf(dir, sizeof(dir), "%s/%s", repo, rel);
	DIR* d = opendir(dir);
	if(!d) { /* fail CLOSED: a folder that cannot be read is not "clean" */
		fprintf(stderr, "gate: cannot read %s\n", rel);
		return 1;
	}
	int hits = 0;
	struct dirent* e;
	for(;;) {
		errno = 0;
		e = readdir(d);
		if(!e) {
			if(errno) { /* r3: an enumeration error is not the end */
				fprintf(stderr, "gate: reading %s failed (errno %d)\n", rel, errno);
				hits++;
			}
			break;
		}
		if(e->d_name[0] == '.')
			continue;
		char sub[700], full[800];
		snprintf(sub, sizeof(sub), "%s/%s", rel, e->d_name);
		snprintf(full, sizeof(full), "%s/%s", repo, sub);
		struct stat st;
		if(stat(full, &st) != 0) {
			fprintf(stderr, "gate: cannot stat %s\n", sub);
			hits++;
			continue;
		}
		if(S_ISDIR(st.st_mode)) {
			if(strcmp(e->d_name, "lodepng"))
				hits += gate_dir(repo, sub);
			continue;
		}
		size_t n = strlen(e->d_name);
		if(n < 2 || strcmp(e->d_name + n - 2, ".c"))
			continue;
		size_t len = 0;
		char* t = (char*)slurp(full, &len);
		if(!t) {
			fprintf(stderr, "gate: cannot read %s\n", sub);
			hits++;
			continue;
		}
		t[len] = 0;
		for(char* at = t; (at = strstr(at, "lodepng_encode")); at++) {
			/* skip mentions in comments: a call has '(' right after the name */
			char* q = at + strlen("lodepng_encode");
			while((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z')
				  || (*q >= '0' && *q <= '9') || *q == '_')
				q++;
			/* r2: whitespace (even a line break) before the call's '(' */
			while(*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')
				q++;
			if(*q == '(') {
				fprintf(stderr, "gate: lodepng encoder call in %s\n", sub);
				hits++;
			}
		}
		free(t);
	}
	closedir(d);
	return hits;
}

int main(int argc, char** argv) {
	if(argc < 2) {
		fprintf(stderr, "usage: %s <repo root>\n", argv[0]);
		return 2;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	char root[128];
	test_fixture_dir("test_png_write_oom", root, sizeof(root));
	assert(MKDIR(root) == 0);
	fill(img_a, 1);
	fill(img_b, 2);

	test_backdrop(root);
	long bad_png = sweep_writer(root, "png_write", via_png_write, true);
	CHECK(bad_png == 0);
	if(argc >= 3 && !strcmp(argv[2], "evidence")) {
		/* manual: lodepng's encoder can crash here (bpmnode_sort) */
		long bad_lode = sweep_writer(root, "lodepng_encode32_file", via_lodepng, false);
		printf("EVIDENCE: the old call (lodepng_encode32_file) gave %ld bad "
			   "outcomes in the same sweep\n", bad_lode);
	}
	ops_writer(root);
	recovery_writer(root);
	ops_backdrop(root);
	interrupt_then_fail(root);
	settle_table(root);
	double_fault(root);
	odd_starts(root);
	/* the gate itself: a call written "lodepng_encode32 (" is caught, and an
	 * unreadable tree fails closed */
	{
		char gdir[200];
		snprintf(gdir, sizeof(gdir), "%s/gate", root);
		assert(MKDIR(gdir) == 0);
		char gsrc[220];
		snprintf(gsrc, sizeof(gsrc), "%s/source", gdir);
		assert(MKDIR(gsrc) == 0);
		char gf[260];
		snprintf(gf, sizeof(gf), "%s/x.c", gsrc);
		static const char spaced[] = "void f(void){ lodepng_encode32 \n (0,0,0,1,1); }\n";
		put_bytes(gf, (const uint8_t*)spaced, sizeof(spaced) - 1);
		CHECK(gate_dir(gdir, "source") == 1);
		CHECK(gate_dir(gdir, "no-such-folder") == 1);
	}
	int hits = gate_dir(argv[1], "source");
	printf("GATE: %d lodepng encoder call(s) left in source/\n", hits);
	CHECK(hits == 0);

	if(failures) {
		printf("test_png_write_oom: %d FAILED\n", failures);
		return 1;
	}
	printf("test_png_write_oom: PASS\n");
	return 0;
}
