/* SEASONAL-BETACOMPOSE (part B): the Beta importer composes the holiday looks
 * of the imported pack from the player's own jar tiles plus our CC0 layers
 * (source/platform/beta_import_season.c), inside the import transaction.
 *
 * Every fixture is synthetic: a jar of seeded-noise PNGs at the canonical
 * sizes whose Beta identity is only the two directory fingerprints, forged
 * with four appended bytes (as tests/test_beta_import.py). No Mojang file is
 * read or embedded. The layers are the repo's assets/seasonal/beta-layers.
 *
 * The oracle below is written independently of the production compositor:
 * its own expected-output table and its own integer pixel rules. Proven:
 *  1. every output pixel = the declared rule over the jar tile + our layer;
 *     pixels where the layer is transparent are the jar pixel bit for bit;
 *     own outputs are byte copies whose sha256 is the manifest's;
 *     exactly the 46 outputs and nothing else under seasonal/;
 *     the pack manifest hashes every output; progress counts 46 of 46;
 *  2. without beta-layers the pack has no seasonal/ and every other file is
 *     byte-identical to the layered import;
 *  3. a changed jar regenerates every output on re-import; the previous
 *     pack is kept whole as Beta-1.7.3-old-1;
 *  4. malformed / wrong-size / missing / replaced layers (not the approved
 *     bytes) drop only their output (a chest group whole); the import
 *     still finishes;
 *  5. out of memory: one allocation of the compose phase fails per import
 *     (all of the first 150, then evenly spaced, then the last; argv[2]
 *     "all" faults every one): the import FAILS with the memory message and
 *     the card is byte-for-byte what it was, or (an allocation lodepng's
 *     decoder may lose by design) it is DONE with all 46 outputs equal to
 *     the oracle. Never a partial or damaged look. A full card at every
 *     output and cancel at every output: FAILED / CANCELLED, card unchanged;
 *  6. a power cut at every publish step: after recovery the live pack is the
 *     old pack or the complete new one;
 *  7. memory: the compose phase's peak is not above the rest of the
 *     import's, nor above the importer's own sheet + lodepng encode of the
 *     same pixels;
 *  8. the compositor's table (approved sha256 per layer) matches the
 *     shipped bytes and assets/seasonal/beta-layers/manifest.json, and every
 *     shipped layer is listed and used.
 *
 * Usage: test_beta_import_season <repo root> [all | <k>]
 *        test_beta_import_season <repo root> emit <dir>
 *   emit (SEASONAL-BETA-E2E fixture, lead ruling (d)): one real import of the
 *   seed-3 jar with the repo's layers into <dir>; the live pack is left at
 *   <dir>/texturepacks/Beta-1.7.3 for test_seasonal_beta_pack_e2e. */

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <zlib.h>

#ifdef _WIN32
#include <malloc.h>
#define usable_size(p) _msize(p)
#else
#include <malloc.h>
#define usable_size(p) malloc_usable_size(p)
#endif

#include "lodepng/lodepng.h"
#include "platform/beta_import_internal.h"

static int failures;
#define CHECK(c)                                                               \
	do {                                                                       \
		if(!(c)) {                                                             \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);       \
			failures++;                                                        \
		}                                                                      \
	} while(0)

static const char* s_repo;

/* ---- allocator, fopen/fwrite and progress seams --------------------------- */

void* __real_malloc(size_t);
void* __real_calloc(size_t, size_t);
void* __real_realloc(void*, size_t);
void __real_free(void*);
FILE* __real_fopen(const char*, const char*);
size_t __real_fwrite(const void*, size_t, size_t, FILE*);
void __real_bi_progress_step(bi_ctx*, int);
enum bi_season_result __real_bi_season_compose(const char*, bi_ctx*, uint64_t*);

enum phase { PH_IDLE, PH_IMPORT, PH_COMPOSE, PH_HUD_GUI2, PH_HUD_ANIM };
static enum phase s_oom_phase = PH_COMPOSE; /* where s_oom_at counts */
static enum phase s_phase;
static long long s_live, s_peak_rest, s_peak_compose, s_compose_base;
static long s_compose_allocs;
static int s_max_done, s_total_seen;
static long s_oom_at;		  /* fail the Nth compose allocation (1-based), 0 off */
static bool s_oom_fired;
static int s_write_fail_at; /* the Nth seasonal output write fails (ENOSPC) */
static int s_open_fail_at;	/* the Nth seasonal output open fails */
static int s_seasonal_opens;
static FILE* s_fail_file;
static bool s_write_fired;
static int s_cancel_at; /* cancel at compose progress step N */
static bool s_cancel_fired;

static void track_add(void* p) {
	if(!p || s_phase == PH_IDLE)
		return;
	s_live += (long long)usable_size(p);
	if(s_phase != PH_COMPOSE && s_live > s_peak_rest)
		s_peak_rest = s_live; /* extraction, gui_2/anim, manifest, swap */
	if(s_phase == PH_COMPOSE && s_live > s_peak_compose)
		s_peak_compose = s_live;
}
static void track_sub(void* p) {
	if(p && s_phase != PH_IDLE)
		s_live -= (long long)usable_size(p);
}
static void* s_oom_caller; /* who got the injected NULL (diagnostics) */
static bool inject(void) {
	if(s_phase != s_oom_phase)
		return false;
	s_compose_allocs++;
	if(s_oom_at && s_compose_allocs == s_oom_at) {
		s_oom_fired = true;
		return true;
	}
	return false;
}
void* __wrap_malloc(size_t n) {
	if(inject()) {
		s_oom_caller = __builtin_return_address(0);
		return NULL;
	}
	void* p = __real_malloc(n);
	track_add(p);
	return p;
}
void* __wrap_calloc(size_t a, size_t b) {
	if(inject()) {
		s_oom_caller = __builtin_return_address(0);
		return NULL;
	}
	void* p = __real_calloc(a, b);
	track_add(p);
	return p;
}
void* __wrap_realloc(void* old, size_t n) {
	if(inject()) {
		s_oom_caller = __builtin_return_address(0);
		return NULL;
	}
	long long old_size = old ? (long long)usable_size(old) : 0;
	void* p = __real_realloc(old, n);
	if(p || n == 0) {
		if(s_phase != PH_IDLE)
			s_live -= old_size;
		track_add(p);
	}
	return p;
}
void __wrap_free(void* p) {
	track_sub(p);
	__real_free(p);
}

/* Round 2 (Astra r1): read-side faults on OUR files (the bundled layers and
 * the harvest moon), i.e. every read of a path under the layer root during
 * the compose phase. One of stat / fopen / fread fails at the k-th such
 * read with errno = s_read_errno (ENOMEM: an allocation inside libc, e.g.
 * newlib's FILE in fopen; EIO: the card). */
enum read_op { RD_NONE, RD_STAT, RD_OPEN, RD_READ, RD_DIRSTAT };
static enum read_op s_read_op;
static int s_read_at, s_read_errno, s_layer_reads;
static bool s_read_fired;
static FILE* s_read_file; /* the layer FILE whose fread fails */

static bool layer_path(const char* path) {
	return s_phase == PH_COMPOSE && path
		&& (strstr(path, "/seasonal/beta-layers/")
			|| strstr(path, "/seasonal/halloween/moon.png"))
		&& !strstr(path, BI_STAGING_NAME);
}

#ifdef _WIN32 /* MinGW-w64: stat() is the CRT function stat64i32 */
int __real_stat64i32(const char*, void*);
int __wrap_stat64i32(const char* path, void* st) {
#else
int __real_stat(const char*, void*);
int __wrap_stat(const char* path, void* st) {
#endif
	/* Round 3: the probe of the layer FOLDER (layer_root) */
	if(s_phase == PH_COMPOSE && s_read_op == RD_DIRSTAT && path) {
		size_t n = strlen(path);
		if(n >= 12 && !strcmp(path + n - 12, "/beta-layers")) {
			s_layer_reads++;
			if(s_layer_reads == s_read_at) {
				s_read_fired = true;
				errno = s_read_errno;
				return -1;
			}
		}
	}
	/* the k-th layer READ starts with its stat (folders are not counted) */
	if(s_read_op != RD_DIRSTAT && layer_path(path) && strstr(path, ".png")) {
		s_layer_reads++;
		if(s_read_op == RD_STAT && s_layer_reads == s_read_at) {
			s_read_fired = true;
			errno = s_read_errno;
			return -1;
		}
	}
#ifdef _WIN32
	return __real_stat64i32(path, st);
#else
	return __real_stat(path, st);
#endif
}

size_t __real_fread(void*, size_t, size_t, FILE*);
size_t __wrap_fread(void* p, size_t sz, size_t n, FILE* f) {
	if(f && f == s_read_file) {
		s_read_file = NULL;
		s_read_fired = true;
		errno = s_read_errno;
		return 0;
	}
	return __real_fread(p, sz, n, f);
}

static void reset_read_seams(void) {
	s_read_op = RD_NONE;
	s_read_at = s_read_errno = s_layer_reads = 0;
	s_read_fired = false;
	s_read_file = NULL;
}

/* IMPORT-LODEPNG-OOM: the encode of gui_2.png / anim.png runs between the
 * return of its composition and the open of its staged file. */
uint8_t* __real_tex_beta_compose_gui2(const char*, const char*, void (*)(void));
uint8_t* __wrap_tex_beta_compose_gui2(const char* a, const char* b, void (*s)(void)) {
	uint8_t* r = __real_tex_beta_compose_gui2(a, b, s);
	if(s_phase == PH_IMPORT)
		s_phase = PH_HUD_GUI2;
	return r;
}
uint8_t* __real_tex_beta_compose_anim(const char*, const char*, void (*)(void));
uint8_t* __wrap_tex_beta_compose_anim(const char* a, const char* b, void (*s)(void)) {
	uint8_t* r = __real_tex_beta_compose_anim(a, b, s);
	if(s_phase == PH_IMPORT)
		s_phase = PH_HUD_ANIM;
	return r;
}
static void hud_phase_end(const char* path, const char* mode) {
	if((s_phase == PH_HUD_GUI2 || s_phase == PH_HUD_ANIM) && mode[0] == 'w'
	   && (strstr(path, "/gui_2.png") || strstr(path, "/anim.png")))
		s_phase = PH_IMPORT;
}

FILE* __wrap_fopen(const char* path, const char* mode) {
	hud_phase_end(path, mode);
	if(mode[0] == 'r' && layer_path(path) && s_read_op == RD_OPEN
	   && s_layer_reads == s_read_at) {
		s_read_fired = true;
		errno = s_read_errno;
		return NULL;
	}
	bool seasonal_write = mode[0] == 'w' && strstr(path, "/seasonal/")
		&& strstr(path, BI_STAGING_NAME);
	if(seasonal_write) {
		s_seasonal_opens++;
		if(s_open_fail_at && s_seasonal_opens == s_open_fail_at) {
			s_write_fired = true;
			errno = ENOSPC;
			return NULL;
		}
	}
	FILE* f = __real_fopen(path, mode);
	if(f && mode[0] == 'r' && layer_path(path) && s_read_op == RD_READ
	   && s_layer_reads == s_read_at)
		s_read_file = f;
	if(f && seasonal_write && s_write_fail_at
	   && s_seasonal_opens == s_write_fail_at)
		s_fail_file = f;
	return f;
}
size_t __wrap_fwrite(const void* p, size_t sz, size_t n, FILE* f) {
	if(f && f == s_fail_file) {
		s_write_fired = true;
		s_fail_file = NULL;
		errno = ENOSPC;
		return n / 2; /* a short write: the card filled up */
	}
	return __real_fwrite(p, sz, n, f);
}

void __wrap_bi_progress_step(bi_ctx* ctx, int done) {
	__real_bi_progress_step(ctx, done);
	if(s_phase == PH_COMPOSE) {
		if(done > s_max_done)
			s_max_done = done;
		if(s_cancel_at && done == s_cancel_at) {
			ctx->cancel = true;
			s_cancel_fired = true;
		}
	}
}

enum bi_season_result __wrap_bi_season_compose(const char* staging, bi_ctx* ctx,
												uint64_t* written) {
	s_phase = PH_COMPOSE;
	s_compose_base = s_live;
	s_peak_compose = s_live;
	enum bi_season_result r = __real_bi_season_compose(staging, ctx, written);
	s_total_seen = ctx->p.total;
	s_phase = PH_IMPORT;
	return r;
}

static void reset_seams(void) {
	s_live = s_peak_rest = s_peak_compose = s_compose_base = 0;
	s_compose_allocs = 0;
	s_oom_at = 0;
	s_oom_fired = false;
	s_oom_phase = PH_COMPOSE;
	s_write_fail_at = s_open_fail_at = s_seasonal_opens = 0;
	s_fail_file = NULL;
	s_write_fired = false;
	s_cancel_at = 0;
	s_cancel_fired = false;
	s_max_done = s_total_seen = 0;
}

/* ---- files ----------------------------------------------------------------- */

static void put(const char* path, const void* data, size_t n) {
	char parent[BI_PATH_MAX];
	snprintf(parent, sizeof(parent), "%s", path);
	char* slash = strrchr(parent, '/');
	if(slash) {
		*slash = 0;
		assert(bi_mkdirs(parent));
	}
	FILE* f = fopen(path, "wb");
	assert(f);
	assert(fwrite(data, 1, n, f) == n);
	assert(fclose(f) == 0);
}

static uint8_t* slurp(const char* path, size_t* n) {
	*n = 0;
	FILE* f = fopen(path, "rb");
	if(!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long len = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t* b = malloc((size_t)len + 1);
	*n = fread(b, 1, (size_t)len, f);
	fclose(f);
	return b;
}

static bool exists(const char* path) {
	struct stat st;
	return stat(path, &st) == 0;
}

static void copy_tree(const char* from, const char* to) {
	DIR* d = opendir(from);
	assert(d);
	assert(bi_mkdirs(to));
	struct dirent* e;
	while((e = readdir(d))) {
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char a[BI_PATH_MAX], b[BI_PATH_MAX];
		snprintf(a, sizeof(a), "%s/%s", from, e->d_name);
		snprintf(b, sizeof(b), "%s/%s", to, e->d_name);
		struct stat st;
		assert(stat(a, &st) == 0);
		if(S_ISDIR(st.st_mode)) {
			copy_tree(a, b);
		} else {
			size_t n;
			uint8_t* data = slurp(a, &n);
			put(b, data, n);
			free(data);
		}
	}
	closedir(d);
}

/* Sorted "rel size crc" lines of every file under root. */
struct snap {
	char** lines;
	size_t n, cap;
};
static void snap_walk(struct snap* s, const char* root, const char* rel,
					  const char* skip) {
	char dir[BI_PATH_MAX];
	snprintf(dir, sizeof(dir), "%s%s%s", root, rel[0] ? "/" : "", rel);
	DIR* d = opendir(dir);
	if(!d)
		return;
	struct dirent* e;
	while((e = readdir(d))) {
		if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char sub[BI_PATH_MAX], full[BI_PATH_MAX];
		snprintf(sub, sizeof(sub), "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
		snprintf(full, sizeof(full), "%s/%s", root, sub);
		if(skip && (!strcmp(sub, skip) || !strcmp(sub, BI_MANIFEST)))
			continue;
		struct stat st;
		assert(stat(full, &st) == 0);
		if(S_ISDIR(st.st_mode)) {
			snap_walk(s, root, sub, skip);
			continue;
		}
		size_t n = 0;
		uint8_t* b = slurp(full, &n);
		char line[BI_PATH_MAX + 40];
		snprintf(line, sizeof(line), "%s %zu %08lx", sub, n,
				 (unsigned long)crc32(0, b, (uInt)n));
		free(b);
		if(s->n == s->cap) {
			s->cap = s->cap ? s->cap * 2 : 128;
			s->lines = realloc(s->lines, s->cap * sizeof(char*));
		}
		size_t len = strlen(line) + 1;
		s->lines[s->n] = malloc(len);
		memcpy(s->lines[s->n++], line, len);
	}
	closedir(d);
}
static int cmp_line(const void* a, const void* b) {
	return strcmp(*(char* const*)a, *(char* const*)b);
}
/* skip: a top-level folder left out (and the pack manifest), or NULL */
static char* snapshot(const char* root, const char* skip) {
	struct snap s = {NULL, 0, 0};
	snap_walk(&s, root, "", skip);
	if(s.n)
		qsort(s.lines, s.n, sizeof(char*), cmp_line);
	size_t total = 1;
	for(size_t i = 0; i < s.n; i++)
		total += strlen(s.lines[i]) + 1;
	char* out = calloc(1, total);
	for(size_t i = 0; i < s.n; i++) {
		strcat(out, s.lines[i]);
		strcat(out, "\n");
		free(s.lines[i]);
	}
	free(s.lines);
	return out;
}

/* ---- the synthetic jar ------------------------------------------------------ */

static uint32_t xs(uint32_t* x) {
	*x ^= *x << 13;
	*x ^= *x >> 17;
	*x ^= *x << 5;
	return *x;
}

/* Seeded noise; alpha is 0, 255, 255 or random (as the Python fixture), so
 * solid, cut-out and translucent pixels all occur. kind 1 = chicken (lots
 * of near-white and pure red pixels for the chick rule). */
static uint8_t* noise_rgba(unsigned w, unsigned h, uint32_t seed, int kind) {
	uint8_t* px = malloc((size_t)w * h * 4);
	uint32_t x = seed * 2654435761u + 7u;
	for(size_t i = 0; i < (size_t)w * h; i++) {
		uint8_t* p = px + i * 4;
		p[0] = (uint8_t)xs(&x);
		p[1] = (uint8_t)xs(&x);
		p[2] = (uint8_t)xs(&x);
		uint32_t a = xs(&x) % 4u;
		p[3] = a == 0 ? 0 : a < 3 ? 255 : (uint8_t)xs(&x);
		if(kind == 1 && i % 3 == 0) {
			uint8_t v = (uint8_t)(170 + xs(&x) % 80u);
			p[0] = v;
			p[1] = (uint8_t)(v - xs(&x) % 30u);
			p[2] = (uint8_t)(v - xs(&x) % 30u);
		} else if(kind == 1 && i % 7 == 1) {
			p[0] = (uint8_t)(150 + xs(&x) % 100u);
			p[1] = (uint8_t)(xs(&x) % 70u);
			p[2] = (uint8_t)(xs(&x) % 70u);
		}
	}
	return px;
}

static uint8_t* encode(const uint8_t* px, unsigned w, unsigned h, size_t* n) {
	unsigned char* png = NULL;
	assert(lodepng_encode32(&png, n, px, w, h) == 0 && png);
	return png;
}

/* Append four bytes so crc32(data) == target (CRC is affine in them). */
static uint8_t* crc_forge(const uint8_t* data, size_t n, uint32_t target,
						  size_t* out_n) {
	uint8_t* b = malloc(n + 4);
	memcpy(b, data, n);
	memset(b + n, 0, 4);
	uint32_t base = (uint32_t)crc32(0, b, (uInt)(n + 4));
	uint32_t col[32];
	for(int bit = 0; bit < 32; bit++) {
		uint32_t m = 1u << bit;
		for(int k = 0; k < 4; k++)
			b[n + k] = (uint8_t)(m >> (8 * k));
		col[bit] = (uint32_t)crc32(0, b, (uInt)(n + 4)) ^ base;
	}
	/* Gaussian elimination over GF(2): find mask with XOR col[bits] = goal. */
	uint32_t rows[32], masks[32];
	int used = 0;
	for(int bit = 0; bit < 32; bit++) {
		uint32_t v = col[bit], m = 1u << bit;
		for(int r = 0; r < used; r++)
			if((v ^ rows[r]) < v) {
				v ^= rows[r];
				m ^= masks[r];
			}
		if(v) {
			rows[used] = v;
			masks[used++] = m;
			/* keep rows sorted by leading bit, descending */
			for(int r = used - 1; r > 0 && rows[r] > rows[r - 1]; r--) {
				uint32_t t = rows[r]; rows[r] = rows[r - 1]; rows[r - 1] = t;
				t = masks[r]; masks[r] = masks[r - 1]; masks[r - 1] = t;
			}
		}
	}
	uint32_t goal = target ^ base, mask = 0;
	for(int r = 0; r < used; r++)
		if((goal ^ rows[r]) < goal) {
			goal ^= rows[r];
			mask ^= masks[r];
		}
	assert(goal == 0);
	for(int k = 0; k < 4; k++)
		b[n + k] = (uint8_t)(mask >> (8 * k));
	assert((uint32_t)crc32(0, b, (uInt)(n + 4)) == target);
	*out_n = n + 4;
	return b;
}

struct zent {
	char name[64];
	uint8_t* data;
	size_t len;
};

static void w16(FILE* f, unsigned v) {
	fputc(v & 255, f);
	fputc((v >> 8) & 255, f);
}
static void w32(FILE* f, uint32_t v) {
	w16(f, v & 0xffff);
	w16(f, v >> 16);
}

/* A stored (method 0) zip. */
static void write_zip(const char* path, struct zent* e, size_t n) {
	char parent[BI_PATH_MAX];
	snprintf(parent, sizeof(parent), "%s", path);
	*strrchr(parent, '/') = 0;
	assert(bi_mkdirs(parent));
	FILE* f = fopen(path, "wb");
	assert(f);
	uint32_t* offs = malloc(n * sizeof(uint32_t));
	for(size_t i = 0; i < n; i++) {
		offs[i] = (uint32_t)ftell(f);
		uint32_t crc = (uint32_t)crc32(0, e[i].data, (uInt)e[i].len);
		w32(f, 0x04034b50u);
		w16(f, 10); w16(f, 0); w16(f, 0); w16(f, 0); w16(f, 0x21);
		w32(f, crc); w32(f, (uint32_t)e[i].len); w32(f, (uint32_t)e[i].len);
		w16(f, (unsigned)strlen(e[i].name)); w16(f, 0);
		fwrite(e[i].name, 1, strlen(e[i].name), f);
		fwrite(e[i].data, 1, e[i].len, f);
	}
	uint32_t cd = (uint32_t)ftell(f);
	for(size_t i = 0; i < n; i++) {
		uint32_t crc = (uint32_t)crc32(0, e[i].data, (uInt)e[i].len);
		w32(f, 0x02014b50u);
		w16(f, 20); w16(f, 10); w16(f, 0); w16(f, 0); w16(f, 0); w16(f, 0x21);
		w32(f, crc); w32(f, (uint32_t)e[i].len); w32(f, (uint32_t)e[i].len);
		w16(f, (unsigned)strlen(e[i].name)); w16(f, 0); w16(f, 0); w16(f, 0);
		w16(f, 0); w32(f, 0); w32(f, offs[i]);
		fwrite(e[i].name, 1, strlen(e[i].name), f);
	}
	uint32_t cd_size = (uint32_t)ftell(f) - cd;
	w32(f, 0x06054b50u); w16(f, 0); w16(f, 0);
	w16(f, (unsigned)n); w16(f, (unsigned)n);
	w32(f, cd_size); w32(f, cd); w16(f, 0);
	assert(fclose(f) == 0);
	free(offs);
}

/* The jar's source pixels, kept for the oracle (dest -> RGBA). */
struct jar_src {
	uint8_t* terrain; /* 256x256 */
	uint8_t* items;
	uint8_t* kz;
	uint8_t* fur;	  /* 64x32 */
	uint8_t* chicken; /* 64x32 */
};

static void free_src(struct jar_src* s) {
	free(s->terrain);
	free(s->items);
	free(s->kz);
	free(s->fur);
	free(s->chicken);
	memset(s, 0, sizeof(*s));
}

static void make_jar(const char* root, uint32_t seed, struct jar_src* src) {
	struct zent e[BI_TEXTURE_COUNT + 1];
	memset(e, 0, sizeof(e));
	size_t n = 0;
	snprintf(e[n].name, sizeof(e[n].name), "net/minecraft/client/Minecraft.class");
	e[n].data = calloc(1, 68);
	memcpy(e[n].data, "\xca\xfe\xba\xbe", 4);
	e[n++].len = 68;
	memset(src, 0, sizeof(*src));
	for(size_t t = 0; t < BI_TEXTURE_COUNT; t++) {
		const struct bi_texture* tx = &bi_textures[t];
		bool chicken = !strcmp(tx->dest, "mob/chicken.png");
		uint8_t* px = noise_rgba(tx->w, tx->h, seed * 1000u + (uint32_t)t, chicken);
		size_t len;
		uint8_t* png = encode(px, tx->w, tx->h, &len);
		if(!strcmp(tx->dest, "terrain.png") || !strcmp(tx->dest, "gui/items.png")) {
			size_t flen;
			uint8_t* forged = crc_forge(png, len, !strcmp(tx->dest, "terrain.png")
										? 0xa27c8dc3u : 0xcd9bfacau, &flen);
			free(png);
			png = forged;
			len = flen;
		}
		snprintf(e[n].name, sizeof(e[n].name), "%s", tx->source[0]);
		e[n].data = png;
		e[n++].len = len;
		uint8_t** keep = !strcmp(tx->dest, "terrain.png") ? &src->terrain
			: !strcmp(tx->dest, "gui/items.png")		  ? &src->items
			: !strcmp(tx->dest, "art/kz.png")			  ? &src->kz
			: !strcmp(tx->dest, "mob/sheep_fur.png")	  ? &src->fur
			: chicken										  ? &src->chicken
															  : NULL;
		if(keep)
			*keep = px;
		else
			free(px);
	}
	char path[BI_PATH_MAX];
	snprintf(path, sizeof(path), "%s/beta/b1.7.3.jar", root);
	write_zip(path, e, n);
	for(size_t i = 0; i < n; i++)
		free(e[i].data);
}

/* <root>/assets with the importer's bundled inputs; layers optional. */
static void make_root(const char* root, bool layers) {
	char a[BI_PATH_MAX], b[BI_PATH_MAX];
	static const char* const files[] = {"gui_2.png", "pointer.png",
										"beta-base/anim.png"};
	for(size_t i = 0; i < 3; i++) {
		snprintf(a, sizeof(a), "%s/assets/%s", s_repo, files[i]);
		snprintf(b, sizeof(b), "%s/assets/%s", root, files[i]);
		size_t n;
		uint8_t* d = slurp(a, &n);
		assert(d);
		put(b, d, n);
		free(d);
	}
	if(layers) {
		snprintf(a, sizeof(a), "%s/assets/seasonal/beta-layers", s_repo);
		snprintf(b, sizeof(b), "%s/assets/seasonal/beta-layers", root);
		copy_tree(a, b);
		snprintf(a, sizeof(a), "%s/assets/seasonal/halloween/moon.png", s_repo);
		snprintf(b, sizeof(b), "%s/assets/seasonal/halloween/moon.png", root);
		size_t n;
		uint8_t* d = slurp(a, &n);
		assert(d);
		put(b, d, n);
		free(d);
	}
	snprintf(b, sizeof(b), "%s/texturepacks", root);
	assert(bi_mkdirs(b));
}

static void paths_for(const char* root, struct bi_paths* p) {
	memset(p, 0, sizeof(*p));
	snprintf(p->beta_dir, sizeof(p->beta_dir), "%s/beta", root);
	snprintf(p->resources_dir, sizeof(p->resources_dir), "%s/beta/resources", root);
	snprintf(p->packs_dir, sizeof(p->packs_dir), "%s/texturepacks", root);
	snprintf(p->assets_dir, sizeof(p->assets_dir), "%s/assets", root);
}

static bi_state run_import(const char* root, int crash_step, bi_ctx* out) {
	struct bi_paths p;
	paths_for(root, &p);
	bi_ctx ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.crash_after_step = crash_step;
	s_phase = PH_IMPORT;
	bi_state st = bi_run_import(&p, &ctx);
	s_phase = PH_IDLE;
	if(out)
		*out = ctx;
	return st;
}

/* ---- the independent oracle ------------------------------------------------- */

enum o_kind { O_OVER, O_RED, O_CART, O_STRAW, O_CHICK, O_LIGHTS, O_OWN, O_MASK };
enum o_src { S_NONE, S_TERRAIN, S_ITEMS, S_KZ, S_FUR, S_CHICKEN };

struct expect {
	const char* out;	/* under <pack>/seasonal/ */
	enum o_src src;
	int idx;			/* tile index, or own file side */
	enum o_kind kind;
	const char* layer;	/* under assets/seasonal/ */
	int group;
};

#define C_ "beta-layers/christmas/"
#define E_ "beta-layers/easter/"
static const struct expect k_expect[] = {
	{"christmas/terrain/8.png", S_TERRAIN, 8, O_OVER, C_ "terrain_8_tnt_side_ribbon.png", 0},
	{"christmas/terrain/9.png", S_TERRAIN, 9, O_OVER, C_ "terrain_9_tnt_top_ribbon.png", 0},
	{"christmas/terrain/35.png", S_TERRAIN, 35, O_OVER, C_ "terrain_35_bookshelf_garland.png", 0},
	{"christmas/terrain/49.png", S_TERRAIN, 49, O_OVER, C_ "terrain_49_glass_frost.png", 0},
	{"christmas/terrain/81.png", S_TERRAIN, 81, O_OVER, C_ "terrain_81_door_wreath.png", 0},
	{"christmas/terrain/82.png", S_TERRAIN, 82, O_OVER, C_ "terrain_82_iron_door_holly.png", 0},
	{"christmas/terrain/84.png", S_TERRAIN, 84, O_OVER, C_ "terrain_84_trapdoor_ribbon.png", 0},
	{"christmas/terrain/121.png", S_TERRAIN, 121, O_OVER, C_ "terrain_121_cake_holly.png", 0},
	/* round 2 (lead ruling): the decorated spruce sapling, tile 63; a bauble
	 * is kept only where the player's sapling pixel is solid */
	{"christmas/terrain/63.png", S_TERRAIN, 63, O_MASK, C_ "terrain_63_sapling_star_baubles.png", 0},
	{"christmas/terrain/25.png", S_TERRAIN, 25, O_RED, C_ "terrain_25_chest_top_present_ribbon.png", 1},
	{"christmas/terrain/26.png", S_TERRAIN, 26, O_RED, C_ "terrain_26_chest_side_present_ribbon.png", 1},
	{"christmas/terrain/27.png", S_TERRAIN, 27, O_RED, C_ "terrain_27_chest_front_present_ribbon.png", 1},
	{"christmas/terrain/41.png", S_TERRAIN, 41, O_RED, C_ "terrain_41_chest_double_front_left_present_ribbon.png", 1},
	{"christmas/terrain/42.png", S_TERRAIN, 42, O_RED, C_ "terrain_42_chest_double_front_right_present_ribbon.png", 1},
	{"christmas/terrain/57.png", S_TERRAIN, 57, O_RED, C_ "terrain_57_chest_double_back_left_present_ribbon.png", 1},
	{"christmas/terrain/58.png", S_TERRAIN, 58, O_RED, C_ "terrain_58_chest_double_back_right_present_ribbon.png", 1},
	{"christmas/terrain-lights/52.png", S_TERRAIN, 52, O_LIGHTS, C_ "terrain_52_leaf_lights.png", 0},
	{"christmas/terrain-lights/53.png", S_TERRAIN, 53, O_LIGHTS, C_ "terrain_53_leaf_lights.png", 0},
	{"christmas/terrain-lights/132.png", S_TERRAIN, 132, O_LIGHTS, C_ "terrain_132_leaf_lights.png", 0},
	{"christmas/terrain-lights/133.png", S_TERRAIN, 133, O_LIGHTS, C_ "terrain_133_leaf_lights.png", 0},
	{"christmas/items/151.png", S_ITEMS, 151, O_CART, C_ "items_151_minecart_present_ribbon.png", 0},
	{"christmas/items/41.png", S_NONE, 16, O_OWN, C_ "items_41_gingerbread_FULL.png", 0},
	{"christmas/art/kz.png", S_KZ, 0, O_OVER, C_ "art_kz_santa_hats.png", 0},
	{"halloween/moon.png", S_NONE, 32, O_OWN, "halloween/moon.png", 0},
	{"easter/terrain/25.png", S_TERRAIN, 25, O_STRAW, E_ "terrain_25_chest_top_basket_eggs.png", 2},
	{"easter/terrain/26.png", S_TERRAIN, 26, O_STRAW, NULL, 2},
	{"easter/terrain/27.png", S_TERRAIN, 27, O_STRAW, E_ "terrain_27_chest_front_basket_bow.png", 2},
	{"easter/terrain/41.png", S_TERRAIN, 41, O_STRAW, E_ "terrain_41_chest_double_front_left_basket_bow.png", 2},
	{"easter/terrain/42.png", S_TERRAIN, 42, O_STRAW, E_ "terrain_42_chest_double_front_right_basket_bow.png", 2},
	{"easter/terrain/57.png", S_TERRAIN, 57, O_STRAW, NULL, 2},
	{"easter/terrain/58.png", S_TERRAIN, 58, O_STRAW, NULL, 2},
	{"easter/terrain/80.png", S_TERRAIN, 80, O_OVER, E_ "terrain_80_torch_paschal_candle.png", 0},
	{"easter/terrain/81.png", S_TERRAIN, 81, O_OVER, E_ "terrain_81_door_palm_cross.png", 0},
	{"easter/terrain/12.png", S_NONE, 16, O_OWN, E_ "terrain_12_easter_lily_FULL.png", 0},
	{"easter/terrain/13.png", S_NONE, 16, O_OWN, E_ "terrain_13_daffodil_FULL.png", 0},
	{"easter/terrain-lights/0.png", S_NONE, 16, O_OWN, E_ "terrain_0_grass_flowers.png", 0},
	{"easter/terrain-lights/52.png", S_TERRAIN, 52, O_LIGHTS, E_ "terrain_52_leaf_blossom.png", 0},
	{"easter/terrain-lights/53.png", S_TERRAIN, 53, O_LIGHTS, E_ "terrain_53_leaf_blossom.png", 0},
	{"easter/items/12.png", S_NONE, 16, O_OWN, E_ "items_12_painted_egg_FULL.png", 0},
	{"easter/items/41.png", S_NONE, 16, O_OWN, E_ "items_41_hot_cross_bun_FULL.png", 0},
	{"easter/art/kz.png", S_KZ, 0, O_OVER, E_ "art_kz_bunny_and_tomb.png", 0},
	{"easter/sun.png", S_NONE, 32, O_OWN, E_ "terrain_sun_sunrise_FULL.png", 0},
	{"easter/mob/sheep_fur.png", S_FUR, 0, O_OVER, E_ "mob_sheep_fur_lamb_bow_bell.png", 0},
	{"easter/mob/chicken.png", S_CHICKEN, 0, O_CHICK, NULL, 0},
	{"holyweek/terrain/81.png", S_TERRAIN, 81, O_OVER, E_ "terrain_81_door_palm_cross.png", 0},
	{"holyweek/items/41.png", S_NONE, 16, O_OWN, E_ "items_41_hot_cross_bun_FULL.png", 0},
};
#undef C_
#undef E_
#define N_EXPECT (sizeof(k_expect) / sizeof(k_expect[0]))

static unsigned o_lum(const uint8_t* p) {
	return 299u * p[0] + 587u * p[1] + 114u * p[2];
}

static int o_sel(enum o_kind k, const uint8_t* p) {
	if(p[3] <= 128)
		return 0;
	int mx = p[0], mn = p[0];
	for(int c = 1; c < 3; c++) {
		if(p[c] > mx) mx = p[c];
		if(p[c] < mn) mn = p[c];
	}
	if(k == O_CART) /* (max-min)/max > 0.3 and brightness > 60 */
		return 10 * (mx - mn) > 3 * (mx > 0 ? mx : 1) && o_lum(p) > 60000u;
	if(k == O_CHICK)
		return (mx - mn < 40 && o_lum(p) > 110000u)
			|| (p[0] > 120 && p[1] < 80 && p[2] < 80);
	return 1;
}

/* colour x clamp(lum/median, 0.45, 1.25) [x weave], round half up. */
static void o_tint(uint8_t* px, int w, int h, enum o_kind k) {
	static const int red[3] = {200, 45, 40}, straw[3] = {222, 186, 112},
					 down[3] = {250, 222, 96};
	const int* c = k == O_STRAW ? straw : k == O_CHICK ? down : red;
	/* median by insertion sort on a copy (independent of qsort) */
	unsigned* v = malloc(sizeof(unsigned) * (size_t)w * h);
	int n = 0;
	for(int i = 0; i < w * h; i++)
		if(o_sel(k, px + i * 4)) {
			unsigned l = o_lum(px + i * 4);
			int j = n++;
			while(j > 0 && v[j - 1] > l) {
				v[j] = v[j - 1];
				j--;
			}
			v[j] = l;
		}
	if(n == 0) {
		free(v);
		return;
	}
	unsigned long long two_med = n & 1 ? 2ull * v[n / 2] : (unsigned long long)v[n / 2 - 1] + v[n / 2];
	free(v);
	if(!two_med)
		two_med = 1;
	for(int y = 0; y < h; y++)
		for(int x = 0; x < w; x++) {
			uint8_t* p = px + (y * w + x) * 4;
			if(!o_sel(k, p))
				continue;
			unsigned long long num = 2ull * o_lum(p), den = two_med;
			if(100 * num < 45 * den) { num = 45; den = 100; }
			if(100 * num > 125 * den) { num = 125; den = 100; }
			int wv = 100;
			if(k == O_STRAW) {
				int shifted = x + ((y >> 1) & 1) * 2;
				wv = shifted % 4 == 0 ? 80 : (y & 1) == 0 ? 106 : 96;
			}
			for(int ch = 0; ch < 3; ch++) {
				unsigned long long top = (unsigned long long)c[ch] * num * (unsigned)wv;
				unsigned long long bot = den * 100ull;
				unsigned long long q = top / bot, r = top % bot;
				if(2 * r >= bot)
					q++;
				p[ch] = (uint8_t)(q > 255 ? 255 : q);
			}
		}
}

static void o_over(uint8_t* d, const uint8_t* l) {
	unsigned la = l[3], sa = d[3];
	if(la == 0)
		return;
	if(la == 255) {
		d[0] = l[0]; d[1] = l[1]; d[2] = l[2]; d[3] = 255;
		return;
	}
	unsigned oa255 = la * 255 + sa * (255 - la);
	if(!oa255) {
		d[0] = d[1] = d[2] = d[3] = 0;
		return;
	}
	for(int c = 0; c < 3; c++)
		d[c] = (uint8_t)((l[c] * la * 255 + d[c] * sa * (255 - la) + oa255 / 2) / oa255);
	d[3] = (uint8_t)((oa255 + 127) / 255);
}

static uint8_t* load_png(const char* path, unsigned* w, unsigned* h) {
	unsigned char* px = NULL;
	if(lodepng_decode32_file(&px, w, h, path))
		return NULL;
	return px;
}

/* The expected RGBA of one output (w x h), from the jar sources + layer. */
static uint8_t* oracle(const struct expect* e, const struct jar_src* s,
					   const char* layers_root, unsigned* w, unsigned* h) {
	const uint8_t* sheet = e->src == S_TERRAIN ? s->terrain
		: e->src == S_ITEMS					   ? s->items
		: e->src == S_KZ					   ? s->kz
		: e->src == S_FUR					   ? s->fur
											   : s->chicken;
	uint8_t* out;
	if(e->src == S_TERRAIN || e->src == S_ITEMS) {
		*w = *h = 16;
		out = malloc(16 * 16 * 4);
		int tx = e->idx % 16 * 16, ty = e->idx / 16 * 16;
		for(int y = 0; y < 16; y++)
			for(int x = 0; x < 16; x++)
				memcpy(out + (y * 16 + x) * 4, sheet + ((ty + y) * 256 + tx + x) * 4, 4);
	} else {
		*w = e->src == S_KZ ? 256 : 64;
		*h = e->src == S_KZ ? 256 : 32;
		out = malloc((size_t)*w * *h * 4);
		memcpy(out, sheet, (size_t)*w * *h * 4);
	}
	if(e->kind == O_RED || e->kind == O_CART || e->kind == O_STRAW || e->kind == O_CHICK)
		o_tint(out, (int)*w, (int)*h, e->kind);
	if(e->layer) {
		char p[BI_PATH_MAX];
		snprintf(p, sizeof(p), "%s/%s", layers_root, e->layer);
		unsigned lw, lh;
		uint8_t* l = load_png(p, &lw, &lh);
		assert(l && lw == *w && lh == *h);
		for(size_t i = 0; i < (size_t)*w * *h; i++) {
			if(e->kind == O_MASK) { /* layer over solid jar pixels only */
				if(l[i * 4 + 3] > 128 && out[i * 4 + 3] > 128)
					memcpy(out + i * 4, l + i * 4, 4);
			} else if(e->kind == O_LIGHTS) {
				bool keep = l[i * 4 + 3] > 128 && out[i * 4 + 3] > 128;
				if(keep)
					memcpy(out + i * 4, l + i * 4, 4);
				else
					memset(out + i * 4, 0, 4);
			} else {
				o_over(out + i * 4, l + i * 4);
			}
		}
		free(l);
	}
	return out;
}

/* sha256 hex of a file */
static void sha_hex(const uint8_t* d, size_t n, char hex[65]) {
	bi_sha256 s;
	bi_sha256_init(&s);
	bi_sha256_update(&s, d, n);
	uint8_t out[32];
	bi_sha256_final(&s, out);
	for(int i = 0; i < 32; i++)
		snprintf(hex + 2 * i, 3, "%02x", out[i]);
}

/* "path": "<rel>" ... "sha256": "<hex>" in a JSON file of ours */
static bool json_lists(const char* json, const char* rel, const char* hex) {
	char key[BI_PATH_MAX + 32];
	snprintf(key, sizeof(key), "\"path\": \"%s\"", rel);
	const char* at = strstr(json, key);
	if(!at)
		return false;
	const char* sha = strstr(at, "\"sha256\": \"");
	const char* next = strstr(at + 1, "\"path\": \"");
	return sha && (!next || sha < next) && strncmp(sha + 11, hex, 64) == 0;
}

/* Verify one pack against the oracle; `present` marks rows expected to exist. */
static void verify_pack(const char* pack, const struct jar_src* s,
						const bool present[N_EXPECT], const char* label) {
	char layers_root[BI_PATH_MAX], manifest_path[BI_PATH_MAX], lay_manifest_path[BI_PATH_MAX];
	snprintf(layers_root, sizeof(layers_root), "%s/assets/seasonal", s_repo);
	snprintf(manifest_path, sizeof(manifest_path), "%s/%s", pack, BI_MANIFEST);
	snprintf(lay_manifest_path, sizeof(lay_manifest_path),
			 "%s/beta-layers/manifest.json", layers_root);
	size_t mn = 0, ln = 0;
	char* manifest = (char*)slurp(manifest_path, &mn);
	char* lay_manifest = (char*)slurp(lay_manifest_path, &ln);
	CHECK(manifest && lay_manifest);
	if(!manifest || !lay_manifest)
		return;
	manifest[mn] = 0;
	lay_manifest[ln] = 0;
	size_t want = 0;
	for(size_t i = 0; i < N_EXPECT; i++) {
		const struct expect* e = &k_expect[i];
		char path[BI_PATH_MAX], rel[BI_PATH_MAX];
		snprintf(rel, sizeof(rel), "seasonal/%s", e->out);
		snprintf(path, sizeof(path), "%s/%s", pack, rel);
		if(!present[i]) {
			if(exists(path)) {
				fprintf(stderr, "%s: %s should be absent\n", label, rel);
				failures++;
			}
			continue;
		}
		want++;
		size_t n = 0;
		uint8_t* bytes = slurp(path, &n);
		if(!bytes) {
			fprintf(stderr, "%s: %s missing\n", label, rel);
			failures++;
			continue;
		}
		char hex[65];
		sha_hex(bytes, n, hex);
		if(!json_lists(manifest, rel, hex)) {
			fprintf(stderr, "%s: pack manifest does not hash %s\n", label, rel);
			failures++;
		}
		if(e->kind == O_OWN) {
			char src[BI_PATH_MAX];
			snprintf(src, sizeof(src), "%s/%s", layers_root, e->layer);
			size_t sn = 0;
			uint8_t* own = slurp(src, &sn);
			if(!own || sn != n || memcmp(own, bytes, n) != 0) {
				fprintf(stderr, "%s: %s is not a byte copy of %s\n", label, rel, e->layer);
				failures++;
			}
			/* the explicit replacement's hash is the provenance manifest's
			 * (the moon is part A's, listed in the E&A manifest) */
			if(strncmp(e->layer, "beta-layers/", 12) == 0
			   && !json_lists(lay_manifest, e->layer + 12, hex)) {
				fprintf(stderr, "%s: beta-layers manifest hash for %s\n", label, e->layer);
				failures++;
			}
			free(own);
			free(bytes);
			continue;
		}
		free(bytes);
		unsigned w, h, gw, gh;
		uint8_t* want_px = oracle(e, s, layers_root, &w, &h);
		uint8_t* got = load_png(path, &gw, &gh);
		size_t bad = 0, kept_src = 0, jar_px = 0;
		if(!got || gw != w || gh != h) {
			bad = 1;
		} else {
			for(size_t k = 0; k < (size_t)w * h * 4; k++)
				bad += got[k] != want_px[k];
		}
		if(bad) {
			size_t first = 0;
			while(got && first + 1 < (size_t)w * h * 4 && got[first] == want_px[first])
				first++;
			fprintf(stderr, "%s: %s differs from the oracle (%zu bytes; first at "
					"byte %zu: got %u, want %u)\n", label, rel, bad, first,
					got ? got[first] : 0u, want_px[first]);
			failures++;
		}
		/* source plus declared layer only: where the layer is transparent
		 * and no tint rule applies, the jar pixel is kept bit for bit */
		if(got && e->kind == O_OVER) {
			char lp[BI_PATH_MAX];
			snprintf(lp, sizeof(lp), "%s/%s", layers_root, e->layer);
			unsigned lw, lh;
			uint8_t* l = load_png(lp, &lw, &lh);
			const uint8_t* sheet = e->src == S_TERRAIN ? s->terrain : e->src == S_KZ
				? s->kz : s->fur;
			for(size_t y = 0; y < h; y++)
				for(size_t x = 0; x < w; x++) {
					size_t k = y * w + x;
					if(l[k * 4 + 3] != 0)
						continue;
					jar_px++;
					size_t sx = x, sy = y;
					if(e->src == S_TERRAIN) {
						sx += (size_t)(e->idx % 16 * 16);
						sy += (size_t)(e->idx / 16 * 16);
					}
					size_t sw = e->src == S_TERRAIN || e->src == S_KZ ? 256 : 64;
					kept_src += memcmp(got + k * 4, sheet + (sy * sw + sx) * 4, 4) == 0;
				}
			free(l);
			if(kept_src != jar_px) {
				fprintf(stderr, "%s: %s changed %zu jar pixels under a transparent layer\n",
						label, rel, jar_px - kept_src);
				failures++;
			}
		}
		free(got);
		free(want_px);
	}
	/* nothing else under seasonal/ */
	char seasonal[BI_PATH_MAX];
	snprintf(seasonal, sizeof(seasonal), "%s/seasonal", pack);
	char* listing = snapshot(seasonal, NULL);
	size_t lines = 0;
	for(const char* c = listing; *c; c++)
		lines += *c == '\n';
	if(lines != want) {
		fprintf(stderr, "%s: %zu files under seasonal/, want %zu\n%s", label,
				lines, want, listing);
		failures++;
	}
	free(listing);
	free(manifest);
	free(lay_manifest);
}

/* The compositor's table (approved hashes) == the shipped bytes == the
 * provenance manifest; every file in beta-layers/ is listed and used. */
static void test_table_and_manifest(void) {
	char root[BI_PATH_MAX], mpath[BI_PATH_MAX];
	snprintf(root, sizeof(root), "%s/assets/seasonal", s_repo);
	snprintf(mpath, sizeof(mpath), "%s/beta-layers/manifest.json", root);
	size_t mn = 0;
	char* m = (char*)slurp(mpath, &mn);
	CHECK(m != NULL);
	if(!m)
		return;
	m[mn] = 0;
	CHECK(BI_SEASON_ROWS == N_EXPECT);
	for(size_t i = 0; i < BI_SEASON_ROWS; i++) {
		const struct bi_season_row* r = &bi_season_rows[i];
		/* the oracle's own table names the same output and layer */
		bool found = false;
		for(size_t k = 0; k < N_EXPECT; k++)
			if(!strcmp(k_expect[k].out, r->out))
				found = (!k_expect[k].layer && !r->layer)
					|| (k_expect[k].layer && r->layer
						&& !strcmp(k_expect[k].layer, r->layer));
		if(!found) {
			fprintf(stderr, "table row %s: not the oracle's output/layer\n", r->out);
			failures++;
		}
		if(!r->layer) {
			CHECK(r->sha256 == NULL);
			continue;
		}
		char p[BI_PATH_MAX], hex[65];
		snprintf(p, sizeof(p), "%s/%s", root, r->layer);
		size_t n = 0;
		uint8_t* d = slurp(p, &n);
		CHECK(d != NULL);
		if(!d)
			continue;
		sha_hex(d, n, hex);
		free(d);
		if(!r->sha256 || strcmp(hex, r->sha256) != 0) {
			fprintf(stderr, "table row %s: approved hash is not the shipped %s\n",
					r->out, r->layer);
			failures++;
		}
		if(!strncmp(r->layer, "beta-layers/", 12) && !json_lists(m, r->layer + 12, hex)) {
			fprintf(stderr, "manifest.json does not list %s with its hash\n", r->layer);
			failures++;
		}
	}
	/* every file in the folder is listed and used by some row */
	static const char* const subs[] = {"christmas", "easter"};
	size_t files = 0;
	for(size_t s = 0; s < 2; s++) {
		char dir[BI_PATH_MAX];
		snprintf(dir, sizeof(dir), "%s/beta-layers/%s", root, subs[s]);
		DIR* d = opendir(dir);
		CHECK(d != NULL);
		struct dirent* e;
		while(d && (e = readdir(d))) {
			if(e->d_name[0] == '.')
				continue;
			files++;
			char rel[BI_PATH_MAX], key[BI_PATH_MAX + 16];
			snprintf(rel, sizeof(rel), "beta-layers/%s/%s", subs[s], e->d_name);
			snprintf(key, sizeof(key), "\"path\": \"%s/%s\"", subs[s], e->d_name);
			bool used = false;
			for(size_t i = 0; i < BI_SEASON_ROWS; i++)
				used |= bi_season_rows[i].layer && !strcmp(bi_season_rows[i].layer, rel);
			if(!used || !strstr(m, key)) {
				fprintf(stderr, "%s: used %d, in manifest %d\n", rel, (int)used,
						strstr(m, key) != NULL);
				failures++;
			}
		}
		if(d)
			closedir(d);
	}
	CHECK(files == 39);
	free(m);
}

/* ---- cases ----------------------------------------------------------------- */

static char s_tmp[BI_PATH_MAX];
static long s_only_k;
static bool s_oom_all; /* argv[2] "all": fault every compose allocation */

static void root_of(char* out, size_t len, const char* name) {
	snprintf(out, len, "%s/%s", s_tmp, name);
	bi_rmtree(out);
}

static void all_present(bool p[N_EXPECT]) {
	for(size_t i = 0; i < N_EXPECT; i++)
		p[i] = true;
}

static long long s_full_peak_rest, s_full_peak_compose, s_full_compose_base;
static long s_full_compose_allocs;
static double s_full_ms;

static double now_ms(void) {
	return (double)clock() * 1000.0 / CLOCKS_PER_SEC;
}

static void test_full_and_regen(void) {
	char root[BI_PATH_MAX], pack[BI_PATH_MAX];
	root_of(root, sizeof(root), "full");
	make_root(root, true);
	struct jar_src s;
	make_jar(root, 3, &s);
	reset_seams();
	double t0 = now_ms();
	bi_ctx ctx;
	bi_state st = run_import(root, 0, &ctx);
	s_full_ms = now_ms() - t0;
	CHECK(st == BI_DONE);
	if(st != BI_DONE)
		fprintf(stderr, "full import: %s\n", ctx.p.msg);
	s_full_peak_rest = s_peak_rest;
	s_full_peak_compose = s_peak_compose;
	s_full_compose_base = s_compose_base;
	s_full_compose_allocs = s_compose_allocs;
	CHECK(s_total_seen == (int)N_EXPECT && s_max_done == (int)N_EXPECT);
	snprintf(pack, sizeof(pack), "%s/texturepacks/%s", root, BI_PACK_NAME);
	bool present[N_EXPECT];
	all_present(present);
	verify_pack(pack, &s, present, "full");
	/* the pack is still recognised as this importer's (BLUR-TOPUP check) */
	CHECK(bi_pack_is_importers(pack));

	/* 2. no beta-layers: no seasonal/, every other file byte-identical */
	char bare[BI_PATH_MAX], bare_pack[BI_PATH_MAX];
	root_of(bare, sizeof(bare), "nolayers");
	make_root(bare, false);
	struct jar_src s2;
	make_jar(bare, 3, &s2);
	free_src(&s2);
	reset_seams();
	CHECK(run_import(bare, 0, NULL) == BI_DONE);
	CHECK(s_compose_allocs == 0 && s_seasonal_opens == 0);
	snprintf(bare_pack, sizeof(bare_pack), "%s/texturepacks/%s", bare, BI_PACK_NAME);
	char seasonal[BI_PATH_MAX];
	snprintf(seasonal, sizeof(seasonal), "%s/seasonal", bare_pack);
	CHECK(!exists(seasonal));
	char* a = snapshot(pack, "seasonal");
	char* b = snapshot(bare_pack, "seasonal");
	CHECK(strcmp(a, b) == 0);
	free(a);
	free(b);

	/* 3. a changed jar regenerates every output; the old pack is kept */
	char* before = snapshot(pack, NULL);
	struct jar_src s3;
	make_jar(root, 4, &s3);
	reset_seams();
	CHECK(run_import(root, 0, NULL) == BI_DONE);
	verify_pack(pack, &s3, present, "regen");
	char old[BI_PATH_MAX];
	snprintf(old, sizeof(old), "%s/texturepacks/%s-old-1", root, BI_PACK_NAME);
	char* kept = snapshot(old, NULL);
	CHECK(strcmp(before, kept) == 0);
	size_t changed = 0;
	for(size_t i = 0; i < N_EXPECT; i++) {
		if(k_expect[i].src == S_NONE)
			continue;
		char p1[BI_PATH_MAX], p2[BI_PATH_MAX];
		snprintf(p1, sizeof(p1), "%s/seasonal/%s", old, k_expect[i].out);
		snprintf(p2, sizeof(p2), "%s/seasonal/%s", pack, k_expect[i].out);
		size_t n1, n2;
		uint8_t* d1 = slurp(p1, &n1);
		uint8_t* d2 = slurp(p2, &n2);
		changed += d1 && d2 && (n1 != n2 || memcmp(d1, d2, n1) != 0);
		free(d1);
		free(d2);
	}
	CHECK(changed == 37); /* every jar-derived output moved with the jar */
	free(before);
	free(kept);
	free_src(&s);
	free_src(&s3);
}

static void test_malformed_layers(void) {
	char root[BI_PATH_MAX], p[BI_PATH_MAX];
	root_of(root, sizeof(root), "malformed");
	make_root(root, true);
	struct jar_src s;
	make_jar(root, 5, &s);
	/* garbage, a valid PNG of the wrong size, a missing file, a cut file */
	snprintf(p, sizeof(p), "%s/assets/seasonal/beta-layers/christmas/terrain_81_door_wreath.png", root);
	put(p, "not a png at all", 16);
	uint8_t* big = noise_rgba(32, 32, 9, 0);
	size_t n;
	uint8_t* png = encode(big, 32, 32, &n);
	snprintf(p, sizeof(p), "%s/assets/seasonal/beta-layers/christmas/terrain_26_chest_side_present_ribbon.png", root);
	put(p, png, n);
	free(big);
	free(png);
	snprintf(p, sizeof(p), "%s/assets/seasonal/beta-layers/easter/art_kz_bunny_and_tomb.png", root);
	CHECK(remove(p) == 0);
	snprintf(p, sizeof(p), "%s/assets/seasonal/beta-layers/christmas/items_41_gingerbread_FULL.png", root);
	uint8_t* full = slurp(p, &n);
	put(p, full, n / 2);
	free(full);
	reset_seams();
	bi_ctx ctx;
	CHECK(run_import(root, 0, &ctx) == BI_DONE);
	bool present[N_EXPECT];
	size_t absent = 0;
	for(size_t i = 0; i < N_EXPECT; i++) {
		const char* o = k_expect[i].out;
		present[i] = !(k_expect[i].group == 1 || !strcmp(o, "christmas/terrain/81.png")
					   || !strcmp(o, "easter/art/kz.png")
					   || !strcmp(o, "christmas/items/41.png"));
		absent += !present[i];
	}
	CHECK(absent == 10);
	char pack[BI_PATH_MAX];
	snprintf(pack, sizeof(pack), "%s/texturepacks/%s", root, BI_PACK_NAME);
	verify_pack(pack, &s, present, "malformed");
	CHECK(s_max_done == (int)N_EXPECT); /* skipped outputs still count as done */
	free_src(&s);
}

/* A card with one good import on it; then every fault leaves it as it was. */
static void prepare_faults(char* root, size_t len, const char* name, char** card) {
	root_of(root, len, name);
	make_root(root, true);
	struct jar_src s;
	make_jar(root, 6, &s);
	free_src(&s);
	reset_seams();
	CHECK(run_import(root, 0, NULL) == BI_DONE);
	make_jar(root, 7, &s); /* the next import brings a different jar */
	free_src(&s);
	char tp[BI_PATH_MAX];
	snprintf(tp, sizeof(tp), "%s/texturepacks", root);
	*card = snapshot(tp, NULL);
}

static bool card_same(const char* root, const char* card) {
	char tp[BI_PATH_MAX];
	snprintf(tp, sizeof(tp), "%s/texturepacks", root);
	char* now = snapshot(tp, NULL);
	bool same = strcmp(now, card) == 0;
	if(!same)
		fprintf(stderr, "card changed:\n--- before\n%s--- after\n%s", card, now);
	free(now);
	return same;
}

static void test_oom(void) {
	char root[BI_PATH_MAX];
	char* card;
	prepare_faults(root, sizeof(root), "oom", &card);
	struct jar_src s;
	make_jar(root, 7, &s); /* same bytes as prepare_faults' seed 7: keep the pixels */
	char save[BI_PATH_MAX], tp[BI_PATH_MAX], pack[BI_PATH_MAX];
	snprintf(save, sizeof(save), "%s-card", root);
	snprintf(tp, sizeof(tp), "%s/texturepacks", root);
	snprintf(pack, sizeof(pack), "%s/%s", tp, BI_PACK_NAME);
	bi_rmtree(save);
	copy_tree(tp, save);
	/* How many allocations the compose phase makes on this card: a counting
	 * pass with a fault far past the end (it never fires). */
	reset_seams();
	s_oom_at = 1L << 30;
	CHECK(run_import(root, 0, NULL) == BI_DONE && !s_oom_fired);
	long total = s_compose_allocs;
	CHECK(bi_rmtree(tp));
	copy_tree(save, tp);
	CHECK(card_same(root, card));
	bool present[N_EXPECT];
	all_present(present);
	/* Each faulted import is a full import (~0.5 s) and the compose phase
	 * makes tens of thousands of allocations (lodepng's encoder), so the
	 * sweep is: every one of the first 150 (each reader, the first sheet
	 * decode, tint and encode), then 150 evenly spaced, then the last.
	 * Invariant for every fault: the import FAILS with the memory message
	 * and the card is byte-for-byte unchanged, OR the fault was one lodepng
	 * tolerates by design (its optional pre-reserve, lodepng.c
	 * zlib_decompress) and the import is DONE with every output exactly the
	 * oracle's. Never a skipped or partial look. */
	long failed = 0, tolerated = 0, runs = 0;
	long stride = !s_oom_all && total > 300 ? (total - 150) / 150 : 1;
	for(long k = s_only_k ? s_only_k : 1; k <= total; k = k < 150 ? k + 1 : k + stride) {
		if(k >= 150 && k + stride > total)
			k = total; /* the last allocation is always in the sweep */
		reset_seams();
		s_oom_at = k;
		bi_ctx ctx;
		bi_state st = run_import(root, 0, &ctx);
		runs++;
		bool ok = s_oom_fired;
		if(ok && st == BI_FAILED) {
			ok = strstr(ctx.p.msg, "memory") && card_same(root, card);
			failed++;
		} else if(ok && st == BI_DONE) {
			int before = failures;
			verify_pack(pack, &s, present, "oom-tolerated");
			ok = failures == before;
			tolerated++;
			CHECK(bi_rmtree(tp));
			copy_tree(save, tp);
		} else {
			ok = false;
		}
		if(!ok) {
			fprintf(stderr, "oom caller %p (reset_seams at %p)\n", s_oom_caller,
					(void*)&reset_seams);
			fprintf(stderr, "oom at compose allocation %ld of %ld: fired %d, "
					"state %d '%s'\n", k, total, (int)s_oom_fired, (int)st,
					ctx.p.msg);
			failures++;
			break;
		}
		if(k == total || s_only_k)
			break;
	}
	printf("OOM: %ld of the compose phase's %ld allocations faulted, one per "
		   "import (1..150, then every %ld-th, then the last): %ld -> FAILED "
		   "'memory' with the card unchanged, %ld tolerated by lodepng -> DONE "
		   "with all 46 outputs equal to the oracle\n",
		   runs, total, stride, failed, tolerated);
	CHECK(s_only_k || (runs >= 150 && failed > 0 && failed + tolerated == runs));
	bi_rmtree(save);
	free_src(&s);
	free(card);
}

static void test_full_card_and_cancel(void) {
	char root[BI_PATH_MAX];
	char* card;
	prepare_faults(root, sizeof(root), "fullsd", &card);
	int fired = 0;
	for(int k = 1; k <= (int)N_EXPECT; k++) {
		for(int mode = 0; mode < 2; mode++) {
			reset_seams();
			if(mode == 0)
				s_write_fail_at = k;
			else if(k == 1 || k == (int)N_EXPECT)
				s_open_fail_at = k;
			else
				continue;
			bi_ctx ctx;
			bi_state st = run_import(root, 0, &ctx);
			CHECK(s_write_fired);
			fired += s_write_fired;
			if(!(st == BI_FAILED && strstr(ctx.p.msg, "holiday looks")
				 && card_same(root, card))) {
				fprintf(stderr, "full card at output %d (mode %d): state %d '%s'\n",
						k, mode, (int)st, ctx.p.msg);
				failures++;
			}
		}
	}
	printf("FULL SD: %d write faults (short write at each of the 46 outputs, "
		   "failed open at the first and last) -> FAILED, card unchanged\n", fired);
	for(int k = 1; k <= (int)N_EXPECT; k++) {
		reset_seams();
		s_cancel_at = k;
		bi_ctx ctx;
		bi_state st = run_import(root, 0, &ctx);
		CHECK(s_cancel_fired);
		if(!(st == BI_CANCELLED && card_same(root, card))) {
			fprintf(stderr, "cancel at output %d: state %d '%s'\n", k, (int)st, ctx.p.msg);
			failures++;
		}
	}
	printf("CANCEL: at each of the 46 outputs -> CANCELLED, card unchanged\n");
	free(card);
}

/* Round 2: a failed READ of one of our files. ENOMEM (an allocation inside
 * stat / fopen / fread) fails the whole import with the card unchanged, at
 * every one of the compose phase's layer reads and each of the three calls.
 * Any other read error (EIO) skips only that look (or its chest group),
 * logged, and the import is DONE with every other output exact. */
static void test_layer_read_faults(void) {
	char root[BI_PATH_MAX];
	char* card;
	prepare_faults(root, sizeof(root), "readfault", &card);
	struct jar_src s;
	make_jar(root, 7, &s);
	char save[BI_PATH_MAX], tp[BI_PATH_MAX], pack[BI_PATH_MAX];
	snprintf(save, sizeof(save), "%s-card", root);
	snprintf(tp, sizeof(tp), "%s/texturepacks", root);
	snprintf(pack, sizeof(pack), "%s/%s", tp, BI_PACK_NAME);
	bi_rmtree(save);
	copy_tree(tp, save);
	/* how many layer reads one compose phase makes */
	reset_seams();
	reset_read_seams();
	CHECK(run_import(root, 0, NULL) == BI_DONE);
	int reads = s_layer_reads;
	CHECK(reads >= 42); /* 42 table rows read a file of ours */
	CHECK(bi_rmtree(tp));
	copy_tree(save, tp);
	static const char* const op_name[] = {"", "stat", "fopen", "fread"};
	int enomem_runs = 0;
	for(int op = RD_STAT; op <= RD_READ; op++)
		for(int k = 1; k <= reads; k++) {
			reset_seams();
			reset_read_seams();
			s_read_op = (enum read_op)op;
			s_read_at = k;
			s_read_errno = ENOMEM;
			bi_ctx ctx;
			bi_state st = run_import(root, 0, &ctx);
			enomem_runs++;
			bool ok = s_read_fired && st == BI_FAILED && strstr(ctx.p.msg, "memory")
				&& card_same(root, card);
			if(!ok) {
				fprintf(stderr, "ENOMEM in %s of layer read %d of %d: fired %d, "
						"state %d '%s'\n", op_name[op], k, reads, (int)s_read_fired,
						(int)st, ctx.p.msg);
				failures++;
				if(st == BI_DONE) { /* put the card back for the next case */
					CHECK(bi_rmtree(tp));
					copy_tree(save, tp);
				}
			}
		}
	printf("READ ENOMEM: %d imports (stat, fopen and fread failing at each of "
		   "the %d layer reads) -> FAILED 'memory', card unchanged\n",
		   enomem_runs, reads);
	/* Round 3 (Astra r2): ENOMEM while probing the layer FOLDER must fail
	 * the import too (it used to read as "no layers" and publish a pack with
	 * no holiday looks at all). */
	reset_seams();
	reset_read_seams();
	s_read_op = RD_DIRSTAT;
	s_read_at = 1;
	s_read_errno = ENOMEM;
	{
		bi_ctx ctx;
		bi_state st = run_import(root, 0, &ctx);
		bool ok = s_read_fired && st == BI_FAILED && strstr(ctx.p.msg, "memory")
			&& card_same(root, card);
		if(!ok) {
			fprintf(stderr, "ENOMEM in the layer-folder probe: fired %d, state %d "
					"'%s'\n", (int)s_read_fired, (int)st, ctx.p.msg);
			failures++;
			if(st == BI_DONE) {
				CHECK(bi_rmtree(tp));
				copy_tree(save, tp);
			}
		}
		printf("FOLDER PROBE ENOMEM: state %d '%s'\n", (int)st, ctx.p.msg);
	}
	/* EIO at the first read (the gingerbread icon, an own file): only that
	 * look is missing, the import is DONE, everything else exact */
	for(int op = RD_STAT; op <= RD_READ; op++) {
		reset_seams();
		reset_read_seams();
		s_read_op = (enum read_op)op;
		s_read_at = 1;
		s_read_errno = EIO;
		bi_ctx ctx;
		bi_state st = run_import(root, 0, &ctx);
		CHECK(s_read_fired && st == BI_DONE);
		bool present[N_EXPECT];
		for(size_t i = 0; i < N_EXPECT; i++)
			present[i] = strcmp(k_expect[i].out, "christmas/items/41.png") != 0;
		verify_pack(pack, &s, present, op_name[op]);
		CHECK(bi_rmtree(tp));
		copy_tree(save, tp);
	}
	printf("READ EIO: stat, fopen and fread of the first layer -> DONE without "
		   "that one look, the other 45 exact\n");
	bi_rmtree(save);
	free_src(&s);
	free(card);
}

/* IMPORT-LODEPNG-OOM: the importer's own gui_2.png and anim.png writes
 * (beta_import_jar.c write_png_rgba). One allocation of the ENCODE of each
 * sheet (after its composition returns, before its file is opened) fails
 * per import. Invariant: the import FAILS and the card is byte-for-byte
 * what it was, or (an allocation the encoder may lose by design) it is DONE
 * and both sheets decode to exactly the clean run's pixels. Never a damaged
 * published sheet, never a crash. */
static uint8_t* pack_rgba(const char* pack, const char* rel, unsigned* w, unsigned* h) {
	char p[BI_PATH_MAX];
	snprintf(p, sizeof(p), "%s/%s", pack, rel);
	return load_png(p, w, h);
}

static void test_hud_encode_oom(void) {
	char root[BI_PATH_MAX];
	char* card;
	prepare_faults(root, sizeof(root), "hudoom", &card);
	char save[BI_PATH_MAX], tp[BI_PATH_MAX], pack[BI_PATH_MAX];
	snprintf(save, sizeof(save), "%s-card", root);
	snprintf(tp, sizeof(tp), "%s/texturepacks", root);
	snprintf(pack, sizeof(pack), "%s/%s", tp, BI_PACK_NAME);
	bi_rmtree(save);
	copy_tree(tp, save);
	static const char* const sheet[2] = {"gui_2.png", "anim.png"};
	static const enum phase ph[2] = {PH_HUD_GUI2, PH_HUD_ANIM};
	/* the clean run: reference pixels and each encode's allocation count */
	long total[2];
	uint8_t* ref[2];
	unsigned rw[2], rh[2];
	for(int s = 0; s < 2; s++) {
		reset_seams();
		s_oom_phase = ph[s];
		s_oom_at = 1L << 30;
		CHECK(run_import(root, 0, NULL) == BI_DONE);
		total[s] = s_compose_allocs;
		ref[s] = pack_rgba(pack, sheet[s], &rw[s], &rh[s]);
		CHECK(ref[s] != NULL && total[s] > 0);
		CHECK(bi_rmtree(tp));
		copy_tree(save, tp);
	}
	for(int s = 0; s < 2; s++) {
		long runs = 0, failed = 0, tolerated = 0;
		long stride = total[s] > 300 ? (total[s] - 150) / 150 : 1;
		for(long k = 1; k <= total[s]; k = k < 150 ? k + 1 : k + stride) {
			if(k >= 150 && k + stride > total[s])
				k = total[s];
			reset_seams();
			s_oom_phase = ph[s];
			s_oom_at = k;
			bi_ctx ctx;
			bi_state st = run_import(root, 0, &ctx);
			runs++;
			bool ok = s_oom_fired;
			if(ok && st == BI_FAILED) {
				failed++;
				ok = card_same(root, card);
			} else if(ok && st == BI_DONE) {
				tolerated++;
				for(int q = 0; q < 2 && ok; q++) {
					unsigned w = 0, h = 0;
					uint8_t* px = pack_rgba(pack, sheet[q], &w, &h);
					ok = px && w == rw[q] && h == rh[q]
						&& memcmp(px, ref[q], (size_t)w * h * 4) == 0;
					if(!ok)
						fprintf(stderr, "%s fault %ld: published %s is %s\n",
								sheet[s], k, sheet[q], px ? "WRONG pixels" : "DAMAGED (does not decode)");
					free(px);
				}
				CHECK(bi_rmtree(tp));
				copy_tree(save, tp);
			} else {
				ok = false;
			}
			if(!ok) {
				fprintf(stderr, "%s encode: allocation %ld of %ld: fired %d, "
						"state %d '%s'\n", sheet[s], k, total[s], (int)s_oom_fired,
						(int)st, ctx.p.msg);
				failures++;
				break;
			}
			if(k == total[s])
				break;
		}
		printf("HUD ENCODE OOM %s: %ld of the encode's %ld allocations faulted "
			   "(1..150, then every %ld-th, then the last): %ld FAILED with the "
			   "card unchanged, %ld DONE with both sheets exact\n", sheet[s],
			   runs, total[s], stride, failed, tolerated);
		CHECK(runs > 0 && failed > 0);
	}
	/* round 2 (Astra r1): both references stay alive until BOTH sweeps are
	 * done -- the anim sweep compares the published gui_2 against ref[0] */
	free(ref[0]);
	free(ref[1]);
	bi_rmtree(save);
	free(card);
}

static void test_power_cut(void) {
	for(int step = 1; step <= 3; step++) {
		char root[BI_PATH_MAX], name[32];
		snprintf(name, sizeof(name), "cut%d", step);
		char* card;
		prepare_faults(root, sizeof(root), name, &card);
		char live[BI_PATH_MAX];
		snprintf(live, sizeof(live), "%s/texturepacks/%s", root, BI_PACK_NAME);
		char* old_pack = snapshot(live, NULL);
		reset_seams();
		run_import(root, step, NULL); /* stops dead after swap step N */
		struct bi_paths p;
		paths_for(root, &p);
		CHECK(bi_recover(&p) == BI_RECOVER_OK);
		/* the live slot holds the old pack whole, or the complete new one */
		char* now = snapshot(live, NULL);
		bool is_old = strcmp(now, old_pack) == 0;
		char seasonal[BI_PATH_MAX];
		snprintf(seasonal, sizeof(seasonal), "%s/seasonal", live);
		char* s_list = snapshot(seasonal, NULL);
		size_t lines = 0;
		for(const char* c = s_list; *c; c++)
			lines += *c == '\n';
		bool is_new_whole = !is_old && lines == N_EXPECT && bi_pack_is_importers(live);
		if(!(is_old || is_new_whole)) {
			fprintf(stderr, "power cut after swap step %d: live pack is neither "
					"the old one nor the whole new one\n", step);
			failures++;
		}
		printf("POWER CUT after swap step %d: live pack = %s\n", step,
			   is_old ? "old pack, byte-identical" : "new pack, 46 seasonal files");
		free(now);
		free(s_list);
		free(old_pack);
		free(card);
	}
}

int main(int argc, char** argv) {
	if(argc < 2) {
		fprintf(stderr, "usage: %s <repo root>\n", argv[0]);
		return 2;
	}
	s_repo = argv[1];
	if(argc >= 4 && !strcmp(argv[2], "emit")) {
		const char* root = argv[3];
		bi_rmtree(root);
		assert(bi_mkdirs(root));
		make_root(root, true);
		struct jar_src s;
		make_jar(root, 3, &s);
		reset_seams();
		bi_ctx ctx;
		bi_state st = run_import(root, 0, &ctx);
		if(st != BI_DONE) {
			fprintf(stderr, "emit: import failed: %s\n", ctx.p.msg);
			return 1;
		}
		printf("emit: %s/texturepacks/%s\n", root, BI_PACK_NAME);
		return 0;
	}
	if(argc >= 3 && !strcmp(argv[2], "all"))
		s_oom_all = true;
	else if(argc >= 3) /* diagnostics: fault only this compose allocation */
		s_only_k = atol(argv[2]);
	snprintf(s_tmp, sizeof(s_tmp), "beta_import_season_tmp");
	bi_rmtree(s_tmp);
	assert(bi_mkdirs(s_tmp));

	test_table_and_manifest();
	test_full_and_regen();
	/* 7. Memory. The importer already holds one 256x256 RGBA sheet while
	 * lodepng encodes it (gui_2.png / anim.png, write_png_rgba). The compose
	 * phase's heaviest step is the same operation on a painting sheet; its
	 * cost depends on how well the pixels compress, and this fixture is
	 * incompressible noise. So the bound is checked against the importer's
	 * own write path on the SAME pixels: for each whole-sheet output, a
	 * 256x256 (or 64x32) buffer plus lodepng_encode32 of it, measured with
	 * the same allocator wrap. The compose peak above its start may not
	 * exceed the largest of those. */
	long long ref = 0;
	static const char* const sheets[] = {"christmas/art/kz.png", "easter/art/kz.png",
										 "easter/mob/sheep_fur.png",
										 "easter/mob/chicken.png"};
	for(size_t i = 0; i < 4; i++) {
		char p[BI_PATH_MAX];
		snprintf(p, sizeof(p), "%s/full/texturepacks/%s-old-1/seasonal/%s", s_tmp,
				 BI_PACK_NAME, sheets[i]);
		unsigned w, h;
		uint8_t* px = load_png(p, &w, &h);
		CHECK(px != NULL);
		if(!px)
			continue;
		s_live = 0;
		s_peak_compose = 0;
		s_phase = PH_COMPOSE;
		uint8_t* copy = malloc((size_t)w * h * 4);
		memcpy(copy, px, (size_t)w * h * 4);
		unsigned char* png = NULL;
		size_t len = 0;
		CHECK(lodepng_encode32(&png, &len, copy, w, h) == 0);
		free(png);
		free(copy);
		s_phase = PH_IDLE;
		if(s_peak_compose > ref)
			ref = s_peak_compose;
		free(px);
	}
	printf("MEMORY: compose phase peak %lld B above its start (%lld B live "
		   "when it starts, %ld allocations); the importer's own sheet+encode "
		   "on the same pixels: %lld B; rest of the import (extraction, "
		   "gui_2/anim, manifest, swap) peaked at %lld B; full import %.0f ms\n",
		   s_full_peak_compose - s_full_compose_base, s_full_compose_base,
		   s_full_compose_allocs, ref, s_full_peak_rest, s_full_ms);
	CHECK(ref > 0 && s_full_peak_compose - s_full_compose_base <= ref);
	CHECK(s_full_peak_compose <= s_full_peak_rest);
	CHECK(s_full_peak_compose - s_full_compose_base > 0);
	test_malformed_layers();
	test_oom();
	test_full_card_and_cancel();
	test_layer_read_faults();
	test_hud_encode_oom();
	test_power_cut();

	bi_rmtree(s_tmp);
	if(failures) {
		printf("test_beta_import_season: %d FAILED\n", failures);
		return 1;
	}
	printf("test_beta_import_season: PASS\n");
	return 0;
}
