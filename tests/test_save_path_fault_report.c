/* Exact Wii path wrappers, existing p04 SDK shim, real host report bytes.
 * This proves independence from save_path's gate, not libfat/IOS liveness. */
#include "network/save_path.h"
#include "platform/thread.h"
#ifndef _WIN32
/* glibc's <fcntl.h> (below) defines the host struct stat via <bits/stat.h>;
 * the p04 shim's <sys/stat.h> defines its own. Name the shim's one apart so
 * both fit in this file. This test never dereferences either struct. */
#define stat p04_shim_stat
#endif
#include <sys/iosupport.h>
#ifndef _WIN32
#undef stat
#endif
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <process.h>
#include <io.h>
#define getpid _getpid
#define write _write
#define read _read
#define close _close
#define unlink _unlink
#else
#define O_BINARY 0
/* p04 supplies only getcwd in its unistd shim. Native host fd ABI here. */
ssize_t write(int, const void*, size_t);
ssize_t read(int, void*, size_t);
int close(int);
int unlink(const char*);
pid_t getpid(void);
#endif

#define REPORT "usb:/apps/cavex-recrafted/hang_report_2.txt"
static const char dump[] = "CAVEWII PANIC: FAULT\nT18 same-thread gate\nEND\n";
static char host_path[1024];
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t events = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static unsigned attempts, blocked, raw_opens, raw_unlinks;
static bool done;
static _Thread_local struct _reent reent;
struct _reent* __getreent(void) { return &reent; }
bool thread_mutex_init(struct thread_mutex* m) { m->initialized = true; return true; }
void thread_mutex_lock(struct thread_mutex* m) {
	assert(m->initialized);
	assert(!pthread_mutex_lock(&events));
	attempts++;
	int rc = pthread_mutex_trylock(&gate);
	assert(rc == 0 || rc == EBUSY);
	if(rc == EBUSY) blocked++;
	assert(!pthread_cond_broadcast(&changed));
	assert(!pthread_mutex_unlock(&events));
	if(rc == EBUSY) assert(!pthread_mutex_lock(&gate));
}
void thread_mutex_unlock(struct thread_mutex* m) {
	assert(m->initialized);
	assert(!pthread_mutex_unlock(&gate));
}

static int unexpected_chdir(const char* p) { (void)p; assert(false); return -1; }
static char* unexpected_cwd(char* p, size_t n) {
	(void)p; (void)n; assert(false); return NULL;
}
static const devoptab_t device = {NULL, NULL};
const devoptab_t* GetDeviceOpTab(const char* p) { (void)p; return &device; }
bool __real_fatInitDefault(void) { return true; }
int __real__open_r(struct _reent* r, const char* p, int flags, int mode) {
	(void)r;
	assert(!strcmp(p, REPORT)); /* absolute path arrives unchanged */
	assert(flags == (O_WRONLY | O_CREAT | O_TRUNC));
	assert(mode == 0666);
	raw_opens++;
	return open(host_path, flags | O_BINARY, mode);
}
int __real__unlink_r(struct _reent* r, const char* p) {
	(void)r; assert(!strcmp(p, REPORT)); raw_unlinks++;
	return unlink(host_path);
}
int __real__stat_r(struct _reent* r, const char* p, struct stat* st) {
	(void)r; (void)p; (void)st; assert(false); return -1;
}
int __real__rmdir_r(struct _reent* r, const char* p) {
	(void)r; (void)p; assert(false); return -1;
}
int __real_rmdir(const char* p) { (void)p; assert(false); return -1; }
int __real__rename_r(struct _reent* r, const char* a, const char* b) {
	(void)r; (void)a; (void)b; assert(false); return -1;
}
DIR* __real_opendir(const char* p) { (void)p; assert(false); return NULL; }
int __real_chdir(const char* p) { return unexpected_chdir(p); }

static void report(void) {
	assert(pthread_mutex_trylock(&gate) == EBUSY);
	unsigned before = attempts;
	int fd = save_path_emergency_open(REPORT, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	assert(fd >= 0);
	assert(write(fd, dump, sizeof dump - 1) == (ssize_t)(sizeof dump - 1));
	assert(close(fd) == 0);
	/* Readback through host libc, independent of the mocked device mapping. */
	fd = open(host_path, O_RDONLY | O_BINARY);
	assert(fd >= 0);
	char bytes[sizeof dump];
	ssize_t got = read(fd, bytes, sizeof bytes);
	if(got != (ssize_t)(sizeof dump - 1))
		fprintf(stderr, "FAIL T18 report bytes: got=%ld expected=%lu errno=%d\n",
			(long)got, (unsigned long)(sizeof dump - 1), errno);
	assert(got == (ssize_t)(sizeof dump - 1));
	assert(!memcmp(bytes, dump, sizeof dump - 1));
	assert(!close(fd));
	assert(save_path_emergency_remove(REPORT) == 0);
	assert(save_path_emergency_remove(REPORT) == -1 && errno == ENOENT);
	assert(attempts == before); /* neither open nor cleanup even tries the gate */
}
int __real_mkdir(const char* p, int mode) {
	assert(!strcmp(p, "sd:/fault-inside-mkdir") && mode == 0777);
	report(); /* fault-handler work, while __wrap_mkdir owns the gate */
	return 0;
}
int __wrap_mkdir(const char*, int);
int __wrap__open_r(struct _reent*, const char*, int, int);
enum job { FAULT, EMERGENCY, NORMAL };
static void* worker(void* arg) {
	enum job job = *(enum job*)arg;
	if(job == FAULT) assert(__wrap_mkdir("sd:/fault-inside-mkdir", 0777) == 0);
	else if(job == EMERGENCY) report();
	else {
		int fd = __wrap__open_r(__getreent(), REPORT, O_WRONLY | O_CREAT | O_TRUNC, 0666);
		assert(fd >= 0 && close(fd) == 0);
	}
	assert(!pthread_mutex_lock(&events));
	done = true;
	assert(!pthread_cond_broadcast(&changed));
	assert(!pthread_mutex_unlock(&events));
	return NULL;
}
static pthread_t start(enum job* job) {
	pthread_t thread;
	done = false;
	assert(!pthread_create(&thread, NULL, worker, job));
	return thread;
}
static void wait_event(bool completion, unsigned blocked_before) {
	struct timespec until;
	assert(!clock_gettime(CLOCK_REALTIME, &until));
	until.tv_sec += 10;
	assert(!pthread_mutex_lock(&events));
	while(completion ? !done : blocked == blocked_before) {
		int rc = pthread_cond_timedwait(&changed, &events, &until);
		if(rc) fprintf(stderr, "FAIL T18 %s: wait=%d attempts=%u blocked=%u done=%d\n",
			completion ? "report completion" : "normal gate wait", rc, attempts, blocked, done);
		assert(rc == 0);
	}
	assert(!pthread_mutex_unlock(&events));
}
int main(void) {
	const char* tmp = getenv("TEMP");
	if(!tmp) tmp = "/tmp";
	int n = snprintf(host_path, sizeof host_path, "%s/t18-report-%ld.txt", tmp, (long)getpid());
	assert(n > 0 && (size_t)n < sizeof host_path);
	assert(save_path_init(unexpected_chdir, unexpected_cwd));
	enum job job = FAULT;
	pthread_t thread = start(&job);
	wait_event(true, 0);
	assert(!pthread_join(thread, NULL));
	assert(attempts == 1 && raw_opens == 1 && raw_unlinks == 2);
	puts("PASS fault inside exact __wrap_mkdir: sealed report readback + cleanup, gate held by same thread");

	save_path_begin();
	job = EMERGENCY;
	thread = start(&job);
	wait_event(true, 0);
	assert(!pthread_join(thread, NULL));
	assert(attempts == 2 && raw_opens == 2 && raw_unlinks == 4);
	puts("PASS hang report: sealed report readback + cleanup while another thread holds gate");

	unsigned blocked_before = blocked;
	job = NORMAL;
	thread = start(&job);
	wait_event(false, blocked_before);
	assert(!done && raw_opens == 2 && attempts == 3);
	save_path_end();
	wait_event(true, 0);
	assert(!pthread_join(thread, NULL));
	assert(raw_opens == 3);
	assert(save_path_emergency_remove(REPORT) == 0);
	puts("PASS normal exact __wrap__open_r: blocks at held gate, opens only after release");

	const char* relative[] = {"hang_report.txt", "sd:hang_report.txt", "/hang_report.txt", ":/hang_report.txt"};
	for(size_t i = 0; i < sizeof relative / sizeof relative[0]; i++) {
		assert(save_path_emergency_open(relative[i], O_WRONLY | O_CREAT | O_TRUNC, 0666) == -1 && errno == EINVAL);
		assert(save_path_emergency_remove(relative[i]) == -1 && errno == EINVAL);
	}
	assert(raw_opens == 3 && raw_unlinks == 5 && attempts == 3);
	puts("PASS emergency path rejects cwd-dependent paths without native I/O or gate access");
	return 0;
}
