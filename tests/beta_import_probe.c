/* Driver for tests/test_beta_import.py: runs the production importer
 * (beta_import.c + beta_import_jar.c) inside a fake SD root.
 *
 *   beta_import_probe table          print the client-jar texture table
 *   beta_import_probe sync   <root>  bi_run_import on the calling thread
 *   beta_import_probe async  <root>  public API: start, poll, selector
 *   beta_import_probe cancel <root>  start, cancel at once, poll
 *
 * <root> holds beta/, texturepacks/ and assets/ like the SD card / game CWD.
 * Prints "STATE <n> <msg>" and "SELECTED <value>"; exit 0 on success. */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>

#include "platform/beta_import_internal.h"

static char s_selected[256];
extern bool bi_test_forbid_join;
static pthread_mutex_t cleanup_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cleanup_cond = PTHREAD_COND_INITIALIZER;
static bool cleanup_held, cleanup_release;

static void hold_asset_cleanup(void) {
	pthread_mutex_lock(&cleanup_lock);
	cleanup_held = true;
	pthread_cond_broadcast(&cleanup_cond);
	while(!cleanup_release) pthread_cond_wait(&cleanup_cond, &cleanup_lock);
	pthread_mutex_unlock(&cleanup_lock);
}

static int cleanup_probe(bool cancel) {
	bi_test_set_asset_cleanup_hook(hold_asset_cleanup);
	assert(beta_import_start());
	pthread_mutex_lock(&cleanup_lock);
	while(!cleanup_held) pthread_cond_wait(&cleanup_cond, &cleanup_lock);
	pthread_mutex_unlock(&cleanup_lock);
	bi_test_forbid_join = true;
	bi_progress p;
	for(int i=0; i<16; i++) {
		beta_import_poll(&p);
		assert(p.state != BI_FAILED && p.state != BI_CANCELLED && p.state != BI_DONE);
		assert(!beta_import_start());
	}
	if(cancel) beta_import_cancel();
	bi_test_forbid_join = false;
	pthread_mutex_lock(&cleanup_lock);
	cleanup_release = true;
	pthread_cond_broadcast(&cleanup_cond);
	pthread_mutex_unlock(&cleanup_lock);
	for(int i=0; i<60000; i++) {
		beta_import_poll(&p);
		if(p.state == BI_FAILED || p.state == BI_CANCELLED) break;
		usleep(1000);
	}
	assert(p.state == (cancel ? BI_CANCELLED : BI_FAILED));
	bi_test_set_asset_cleanup_hook(NULL);
	puts("PASS held asset cleanup: poll returns, no join or new import until completion");
	return 0;
}

/* sync-oom-ogg (IMPORT-KEEP-SOUNDS): the build wraps malloc, realloc and
 * stb_vorbis_stream_length_in_samples; once Vorbis has opened a stream, the
 * next allocation (grow_pcm, the PCM buffer) fails, so beta_import_sound.c takes
 * its real DEC_OOM "skipped: out of memory" path for every Ogg sound. */
static bool s_oom_ogg, s_fail_next_realloc;
/* sync-fail-carry-read: every read-open of a file inside the OLD pack
 * (texturepacks/Beta-1.7.3/) fails with EIO, so the sound carry's copy fails. */
static bool s_fail_carry_read;
/* sync-fail-readdir: env CW_FAULT_DIR (exact opendir path) and CW_FAULT_AFTER
 * (entries returned first). Armed by the first write into staging, i.e. after
 * bi_recover and before the sound carry; the next opendir of that path gets a
 * readdir that fails with EIO after CW_FAULT_AFTER entries (one shot). */
static bool s_fault_mode, s_fault_armed;
static DIR* s_fault_dir;
static int s_fault_left, s_fault_hits;
static DIR* s_fake_dir; /* IMPORT-SAFE: CW_FAKE_DIRENT_*, see below */
static struct dirent s_fake_entry;

/* Code Review 2026-12-11 finding 4: cross-thread cancel barrier modes. */
enum cancel_barrier_mode {
	CB_NONE = 0,
	CB_EXTRACT,
	CB_SOUND,
	CB_POST_MANIFEST,
};
static enum cancel_barrier_mode s_cb_mode;
static pthread_mutex_t s_cb_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cb_cond = PTHREAD_COND_INITIALIZER;
static bool s_cb_hit, s_cb_release;

static void cancel_barrier_hit(void) {
	pthread_mutex_lock(&s_cb_lock);
	if(!s_cb_hit) {
		s_cb_hit = true;
		pthread_cond_broadcast(&s_cb_cond);
		while(!s_cb_release)
			pthread_cond_wait(&s_cb_cond, &s_cb_lock);
	}
	pthread_mutex_unlock(&s_cb_lock);
}

FILE* __real_fopen(const char*, const char*);
FILE* __wrap_fopen(const char* path, const char* mode) {
	if(s_fail_carry_read && strstr(path, "texturepacks/Beta-1.7.3/")
	   && mode[0] == 'r') {
		errno = EIO;
		return NULL;
	}
	if(s_fault_mode && mode[0] == 'w' && strstr(path, BI_STAGING_NAME "/"))
		s_fault_armed = true;
	FILE* f = __real_fopen(path, mode);
	if(f && mode[0] == 'w') {
		if(s_cb_mode == CB_EXTRACT && strstr(path, BI_STAGING_NAME "/")
		   && strstr(path, ".png"))
			cancel_barrier_hit();
		else if(s_cb_mode == CB_SOUND
				&& strstr(path, BI_STAGING_NAME "/sound/")
				&& strstr(path, ".wav"))
			cancel_barrier_hit();
	}
	return f;
}
DIR* __real_opendir(const char*);
DIR* __wrap_opendir(const char* path) {
	DIR* d = __real_opendir(path);
	const char* want = getenv("CW_FAULT_DIR");
	const char* fake = getenv("CW_FAKE_DIRENT_DIR");
	if(getenv("CW_FAULT_ARM") && s_fault_mode)
		s_fault_armed = true;
	if(d && fake && !strcmp(path, fake))
		s_fake_dir = d;
	if(d && s_fault_armed && !s_fault_dir && want && !strcmp(path, want)) {
		s_fault_dir = d;
		s_fault_left = atoi(getenv("CW_FAULT_AFTER") ? getenv("CW_FAULT_AFTER") : "0");
	}
	return d;
}
struct dirent* __real_readdir(DIR*);
struct dirent* __wrap_readdir(DIR* d) {
	if(d && d == s_fault_dir) {
		if(s_fault_left-- <= 0) {
			s_fault_dir = (DIR*)1; /* one shot, never matches again */
			s_fault_hits++;
			errno = EIO;
			return NULL;
		}
	}
	struct dirent* e = __real_readdir(d);
	if(!e && d && d == s_fake_dir && getenv("CW_FAKE_DIRENT_NAME")) {
		int saved = errno;
		s_fake_dir = NULL; /* once per scan */
		memset(&s_fake_entry, 0, sizeof(s_fake_entry));
		snprintf(s_fake_entry.d_name, sizeof(s_fake_entry.d_name), "%s",
				 getenv("CW_FAKE_DIRENT_NAME"));
		errno = saved;
		return &s_fake_entry;
	}
	return e;
}
/* ---- IMPORT-SAFE seams (all inert unless their env var is set) ----------
 * CW_FAULT_ARM=1: the readdir fault above is armed from the start (the pack
 *   lookup now runs BEFORE staging exists).
 * CW_FAKE_DIRENT_DIR + CW_FAKE_DIRENT_NAME: a scan of that exact opendir path
 *   lists one extra entry after the real ones. On a case-insensitive host
 *   (NTFS, like the card's FAT) "BETA-1.7.3" then stats as the real folder:
 *   a second case variant in the listing.
 * CW_STAT_FAULT_NAME (+ CW_STAT_FAULT_NTH, default 1; CW_STAT_FAULT_ERRNO,
 *   default EIO): stat() of a path whose LAST component equals NAME ignoring
 *   case fails once, on that exact path's NTH stat (path + occurrence).
 *   CW_STAT_FAULT_EXACT=1 compares NAME with its capitals (one case variant).
 * CW_RENAME_FAIL_FROM=N (+ CW_RENAME_FAIL_COUNT, default: all later ones):
 *   folder renames (anything but the manifest's own tmp rename) are numbered
 *   from 1; number N and the COUNT-1 after it fail with EIO. */
static int s_stat_hits, s_rename_hits, s_rename_seen;
static bool s_stat_spent;
static struct {
	char path[BI_PATH_MAX];
	int seen;
} s_stat_paths[16];
static bool name_eq_ci(const char* a, const char* b) {
	for(; *a && *b; a++, b++)
		if(tolower((unsigned char)*a) != tolower((unsigned char)*b))
			return false;
	return !*a && !*b;
}
static bool stat_fault(const char* path) {
	const char* want = getenv("CW_STAT_FAULT_NAME");
	if(!want || s_stat_spent)
		return false;
	const char* base = strrchr(path, '/');
	base = base ? base + 1 : path;
	if(getenv("CW_STAT_FAULT_EXACT") ? strcmp(base, want) != 0
									 : !name_eq_ci(base, want))
		return false;
	int nth = atoi(getenv("CW_STAT_FAULT_NTH") ? getenv("CW_STAT_FAULT_NTH") : "1");
	for(size_t i = 0; i < sizeof(s_stat_paths) / sizeof(*s_stat_paths); i++) {
		if(s_stat_paths[i].path[0] && strcmp(s_stat_paths[i].path, path))
			continue;
		snprintf(s_stat_paths[i].path, sizeof(s_stat_paths[i].path), "%s", path);
		if(++s_stat_paths[i].seen != nth)
			return false;
		s_stat_spent = true;
		s_stat_hits++;
		errno = atoi(getenv("CW_STAT_FAULT_ERRNO") ? getenv("CW_STAT_FAULT_ERRNO") : "5");
		return true;
	}
	return false;
}
#ifdef _WIN32 /* MinGW-w64: stat() is the CRT function stat64i32 */
int __real_stat64i32(const char*, void*);
int __wrap_stat64i32(const char* path, void* st) {
	return stat_fault(path) ? -1 : __real_stat64i32(path, st);
}
#else
int __real_stat(const char*, void*);
int __wrap_stat(const char* path, void* st) {
	return stat_fault(path) ? -1 : __real_stat(path, st);
}
#endif
int __real_rename(const char*, const char*);
int __wrap_rename(const char* from, const char* to) {
	if(s_cb_mode == CB_POST_MANIFEST && !strstr(from, BI_MANIFEST))
		cancel_barrier_hit();
	const char* first = getenv("CW_RENAME_FAIL_FROM");
	if(first && !strstr(from, BI_MANIFEST)) {
		int n = ++s_rename_seen, a = atoi(first);
		const char* count = getenv("CW_RENAME_FAIL_COUNT");
		if(n >= a && (!count || n < a + atoi(count))) {
			s_rename_hits++;
			errno = EIO;
			return -1;
		}
	}
	return __real_rename(from, to);
}
static int s_oom_injected;
typedef struct stb_vorbis stb_vorbis;
unsigned __real_stb_vorbis_stream_length_in_samples(stb_vorbis*);
unsigned __wrap_stb_vorbis_stream_length_in_samples(stb_vorbis* v) {
	unsigned length = __real_stb_vorbis_stream_length_in_samples(v);
	if(s_oom_ogg)
		s_fail_next_realloc = true; /* armed after, never inside, the call */
	return length;
}
/* GCC folds grow_pcm's realloc(NULL, n) into malloc(n), so both are wrapped;
 * the first allocation after the length hint is the PCM buffer. */
void* __real_realloc(void*, size_t);
void* __wrap_realloc(void* p, size_t size) {
	if(s_fail_next_realloc) {
		s_fail_next_realloc = false;
		s_oom_injected++;
		return NULL;
	}
	return __real_realloc(p, size);
}
void* __real_malloc(size_t);
void* __wrap_malloc(size_t size) {
	if(s_fail_next_realloc) {
		s_fail_next_realloc = false;
		s_oom_injected++;
		return NULL;
	}
	return __real_malloc(size);
}

static bool record_select(const char* value) {
	snprintf(s_selected, sizeof(s_selected), "%s", value);
	return true;
}

static int poll_to_end(void) {
	bi_progress p;
	for(int i = 0; i < 60000; i++) { /* <= 60 s */
		beta_import_poll(&p);
		if(p.state == BI_DONE || p.state == BI_FAILED
		   || p.state == BI_CANCELLED)
			break;
		usleep(1000);
	}
	beta_import_poll(&p); /* selection happens on this main-thread poll */
	printf("STATE %d %s\n", (int)p.state, p.msg);
	printf("SOUNDS %d %d\n", (int)p.sounds_imported, p.sounds_count);
	printf("KEPT %d\n", p.sounds_kept);
	printf("ARCHIVED [%s]\n", p.archived);
	if(s_selected[0])
		printf("SELECTED %s\n", s_selected);
	return (int)p.state;
}

int main(int argc, char** argv) {
	if(argc >= 2 && !strcmp(argv[1], "table")) {
		for(size_t i = 0; i < BI_TEXTURE_COUNT; i++)
			printf("%s %s %s %u %u\n", bi_textures[i].dest,
				   bi_textures[i].source[0],
				   bi_textures[i].source[1] ? bi_textures[i].source[1] : "-",
				   bi_textures[i].w, bi_textures[i].h);
		return 0;
	}
	if(argc < 3 || chdir(argv[2]) != 0) {
		fprintf(stderr, "usage: beta_import_probe sync|sync-crash-N|sync-oom-ogg|sync-fail-carry-read|sync-fail-readdir|recover|async|cancel <root>\n");
		return 2;
	}
	if(!strcmp(argv[1], "is-importers")) { /* BLUR-TOPUP: argv[3] = pack */
		printf("IMPORTERS %d\n",
			   argc > 3 && bi_pack_is_importers(argv[3]) ? 1 : 0);
		return 0;
	}
	if(!strcmp(argv[1], "cleanup")) return cleanup_probe(false);
	if(!strcmp(argv[1], "cleanup-cancel")) return cleanup_probe(true);
	if(!strcmp(argv[1], "sync-oom-ogg"))
		s_oom_ogg = true; /* every Ogg decode fails its PCM allocation */
	if(!strcmp(argv[1], "sync-fail-carry-read"))
		s_fail_carry_read = true;
	if(!strcmp(argv[1], "sync-fail-readdir"))
		s_fault_mode = true;
	if(!strcmp(argv[1], "recover")) { /* IMPORT-SAFE: the boot recovery alone */
		struct bi_paths paths;
		bi_default_paths(&paths);
		int result = (int)bi_recover(&paths);
		printf("RECOVERED %d STAT_FAULTS %d READDIR_FAULTS %d\n", result,
			   s_stat_hits, s_fault_hits);
		return 0;
	}
	/* sync-crash-N (IMPORT-SAFE): power cut after swap step N, no cleanup. */
	int crash = !strncmp(argv[1], "sync-crash-", 11) ? atoi(argv[1] + 11) : 0;
	if(!strcmp(argv[1], "sync") || crash || s_oom_ogg || s_fail_carry_read
	   || s_fault_mode) {
		struct bi_paths paths;
		bi_default_paths(&paths);
		bi_ctx ctx;
		memset(&ctx, 0, sizeof(ctx));
		ctx.crash_after_step = crash;
		bi_state st = bi_run_import(&paths, &ctx);
		printf("STATE %d %s\n", (int)st, ctx.p.msg);
		printf("KEPT %d SKIPPED_MEMORY %d OOM_INJECTED %d READDIR_FAULTS %d\n",
			   ctx.p.sounds_kept, ctx.p.sounds_skipped_memory, s_oom_injected,
			   s_fault_hits);
		printf("ARCHIVED [%s] STAT_FAULTS %d RENAME_FAULTS %d\n", ctx.p.archived,
			   s_stat_hits, s_rename_hits);
		return st == BI_DONE ? 0 : 1;
	}
	if(!strcmp(argv[1], "cancel-extract"))
		s_cb_mode = CB_EXTRACT;
	else if(!strcmp(argv[1], "cancel-sound"))
		s_cb_mode = CB_SOUND;
	else if(!strcmp(argv[1], "cancel-post-manifest"))
		s_cb_mode = CB_POST_MANIFEST;
	beta_import_set_selector(record_select);
	if(!beta_import_available()) {
		printf("STATE -1 not available\n");
		return 1;
	}
	if(!beta_import_start())
		return 1;
	if(beta_import_start()) { /* second start while busy must refuse */
		printf("DOUBLE START accepted\n");
		return 1;
	}
	if(s_cb_mode != CB_NONE) {
		bool hit = false;
		bi_progress p;
		for(int i = 0; i < 60000; i++) {
			pthread_mutex_lock(&s_cb_lock);
			hit = s_cb_hit;
			pthread_mutex_unlock(&s_cb_lock);
			if(hit)
				break;
			beta_import_poll(&p);
			if(p.state == BI_DONE || p.state == BI_FAILED
			   || p.state == BI_CANCELLED)
				break;
			usleep(1000);
		}
		if(!hit) {
			printf("BARRIER NOT HIT\n");
			return 1;
		}
		beta_import_cancel();
		pthread_mutex_lock(&s_cb_lock);
		s_cb_release = true;
		pthread_cond_broadcast(&s_cb_cond);
		pthread_mutex_unlock(&s_cb_lock);
		int st = poll_to_end();
		printf("BARRIER_HIT 1\n");
		if(s_cb_mode == CB_POST_MANIFEST)
			return st == BI_DONE ? 0 : 1;
		return st == BI_CANCELLED ? 0 : 1;
	}
	if(!strcmp(argv[1], "cancel"))
		beta_import_cancel();
	int st = poll_to_end();
	if(!strcmp(argv[1], "cancel"))
		return st == BI_CANCELLED ? 0 : 1;
	return st == BI_DONE ? 0 : 1;
}
