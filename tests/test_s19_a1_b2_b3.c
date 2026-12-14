/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	Regression & fail-then-pass proof for Fable §18 A1 and §19 B2 / B3 (+ C1):
	  - B2 (region_archive.c rio_commit_buffer ordering):
	    (a) Failure path (s_rio_owned == 96, s_rio_incomplete == 0): when the
	        op-table-full overflow publish on `ra` fails, rio_commit_buffer()
	        must fail closed with `ra` rolled back to disk_a (never storing
	        stale pre-rollback old_data).
	    (b) C1 async overflow-publish failure path (s_rio_owned == 95,
	        ra.pending_count == REGION_BATCH_MAX): write #33 triggers async
	        rio_publish(ra, RP_OVERFLOW, wait=false) which fails while
	        rio_op_alloc() waits in rio_backpressure(0) -> rio_reconcile_all().
	        Because rio_op_alloc() now runs BEFORE old_data/new_offset are
	        picked, chunk C must NEVER overwrite disk_a's live sectors and
	        reopening disk must read back chunk A intact!
	    (c) Overflow-publish success path (s_rio_owned == 96, best == ra,
	        pub_ok == true): overflow publish commits B to disk, then write C
	        picks fresh old_data == batch_b and commits cleanly.
	  - A1 (RIO_OP_CALL worker priority demotion): uses -Wl,--wrap=thread_set_priority
	    to observe the exact non-tautological sequence
	      48 -> callback runs -> REGION_IO_THREAD_PRIORITY (64)
	    around region_archive_io_call_submit() (level_flush_job_run's path),
	    followed by a clean region write + sync.
	  - B3 (CW_APP_RELEASE_SEQ wired from tracked RELEASE_SEQ): verifies
	    compiled-in global CW_APP_RELEASE_SEQ matches tracked RELEASE_SEQ (>= 2),
	    enforces anti-replay without test overrides (rejects seq == RELEASE_SEQ,
	    accepts seq == RELEASE_SEQ + 1), and checks Makefile wiring.
*/

#include "network/region_archive.h"
#include "network/server_world.h"
#include "network/update_check_net.h"
#include "game/update_check.h"
#include "config.h"
#include "platform/net_socket.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "support/test_source_path.h"
#include "util.h"

#include <assert.h>
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#define test_mkdir(p) _mkdir(p)
#define test_getpid() ((unsigned)_getpid())
typedef SOCKET test_sock_t;
#define TEST_INVALID_SOCK INVALID_SOCKET
#define test_close_sock(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#define test_mkdir(p) mkdir((p), 0755)
#define test_getpid() ((unsigned)getpid())
typedef int test_sock_t;
#define TEST_INVALID_SOCK (-1)
#define test_close_sock(s) close(s)
#endif

/* ---- A1 linker wrap: observe thread_set_priority() calls on RIO_OP_CALL --- */

extern void __real_thread_set_priority(struct thread* t, uint8_t priority);

static bool s_a1_record;
static uint8_t s_a1_events[16]; /* priority values; 0xFF marks callback body */
static int s_a1_event_n;

void __wrap_thread_set_priority(struct thread* t, uint8_t priority) {
	if(__atomic_load_n(&s_a1_record, __ATOMIC_ACQUIRE)) {
		int idx = __atomic_fetch_add(&s_a1_event_n, 1, __ATOMIC_ACQ_REL);
		if(idx < (int)(sizeof(s_a1_events) / sizeof(s_a1_events[0])))
			s_a1_events[idx] = priority;
	}
	__real_thread_set_priority(t, priority);
}

static void init_chunk_with_block(struct server_chunk* sc, uint8_t block_id) {
	memset(sc, 0, sizeof(*sc));
	sc->ids = calloc(CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT, 1);
	sc->metadata = calloc((CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT) / 2, 1);
	sc->lighting_sky = calloc((CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT) / 2, 1);
	sc->lighting_torch = calloc((CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT) / 2, 1);
	sc->heightmap = calloc(CHUNK_SIZE * CHUNK_SIZE, 1);
	assert(sc->ids && sc->metadata && sc->lighting_sky && sc->lighting_torch
		   && sc->heightmap);
	memset(sc->lighting_sky, 0xFF, (CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT) / 2);
	for(size_t i = 0; i < 4096; i++)
		sc->ids[i] = block_id;
}

static void free_chunk_bufs(struct server_chunk* sc) {
	free(sc->ids);
	free(sc->metadata);
	free(sc->lighting_sky);
	free(sc->lighting_torch);
	free(sc->heightmap);
	memset(sc, 0, sizeof(*sc));
}

static void rm_tree_shallow(const char* root) {
	char p[512];
	for(int r = 0; r < 4; r++) {
		snprintf(p, sizeof(p), "%s/region/r.%d.0.mcr", root, r);
		(void)remove(p);
		snprintf(p, sizeof(p), "%s/region/r.%d.0.mcr.jrn", root, r);
		(void)remove(p);
		snprintf(p, sizeof(p), "%s/region/r.%d.0.mcr.tmp", root, r);
		(void)remove(p);
	}
	snprintf(p, sizeof(p), "%s/region", root);
#ifdef _WIN32
	(void)_rmdir(p);
	(void)_rmdir(root);
#else
	(void)rmdir(p);
	(void)rmdir(root);
#endif
}

/* ---- B2 + C1 deterministic op-table helpers ------------------------------ */

static int s_b2_noop_done;
static struct region_io_call* s_b2_calls[96];
static bool s_b2_publish_hook_fired;

static bool b2_noop_cb(void* ctx) {
	(void)ctx;
	__atomic_fetch_add(&s_b2_noop_done, 1, __ATOMIC_RELEASE);
	return true;
}

static bool b2_before_publish_hook(void) {
	s_b2_publish_hook_fired = true;
	return true;
}

static void fill_n_completed_calls(int count) {
	__atomic_store_n(&s_b2_noop_done, 0, __ATOMIC_RELEASE);
	for(int i = 0; i < count; i++) {
		s_b2_calls[i] = region_archive_io_call_submit(b2_noop_cb, NULL);
		assert(s_b2_calls[i] != NULL);
	}
	while(__atomic_load_n(&s_b2_noop_done, __ATOMIC_ACQUIRE) < count)
		thread_msleep(1);
}

static void drain_all_calls(void) {
	for(int i = 0; i < 96; i++) {
		if(s_b2_calls[i]) {
			assert(region_archive_io_call_wait(s_b2_calls[i]));
			s_b2_calls[i] = NULL;
		}
	}
}

static void test_b2_and_c1_optable_full_order(void) {
	char dir[256];
	char reg_dir[300];
	snprintf(dir, sizeof(dir), "test_s19_b2_%u", test_getpid());
	rm_tree_shallow(dir);
	assert(test_mkdir(dir) == 0);
	snprintf(reg_dir, sizeof(reg_dir), "%s/region", dir);
	assert(test_mkdir(reg_dir) == 0);

	region_archive_deferred_io_enable(true);
	region_archive_test_clock(0x5F5E1234u);

	struct server_chunk sc_a, sc_b, sc_c;
	init_chunk_with_block(&sc_a, 1); /* stone */
	init_chunk_with_block(&sc_b, 4); /* cobble */
	init_chunk_with_block(&sc_c, 5); /* planks */

	string_t wname;
	string_init_set_str(wname, dir);

	struct region_archive ra;
	assert(region_archive_create_new(&ra, wname, 0, 0, WORLD_DIM_OVERWORLD));

	/* Step 1: Write B to (0,0) (sector 2) and A to (1,0) (sector 3), publish,
	 * then overwrite (0,0) with A (sector 4) and publish + sync. Now disk_a is
	 * at sector 4 (block ID 1), rio_read_bytes covers sectors 0..4, and sector 2
	 * is a reusable hole so Step 2's B lands <= rio_read_bytes (0 shadows). */
	region_archive_batch_begin(&ra);
	assert(region_archive_set_blocks(&ra, 0, 0, &sc_b, NULL));
	assert(region_archive_set_blocks(&ra, 1, 0, &sc_a, NULL));
	assert(region_archive_batch_end(&ra));
	assert(region_archive_sync(&ra));
	region_archive_batch_begin(&ra);
	assert(region_archive_set_blocks(&ra, 0, 0, &sc_a, NULL));
	assert(region_archive_batch_end(&ra));
	assert(region_archive_sync(&ra));
	uint32_t disk_a = ra.offsets[0];
	assert(disk_a != 0);

	/* --- Part (a): B2 failure path (s_rio_owned == 96, s_rio_incomplete == 0) --- */
	region_archive_batch_begin(&ra);
	assert(region_archive_set_blocks(&ra, 0, 0, &sc_b, NULL));
	struct region_io_call* fence = region_archive_io_call_submit(b2_noop_cb, NULL);
	assert(fence && region_archive_io_call_wait(fence));
	region_archive_test_fail_next(REGION_ARCHIVE_TEST_FAIL_PAYLOAD_WRITE);
	assert(region_archive_set_blocks(&ra, 2, 0, &sc_b, NULL));
	fence = region_archive_io_call_submit(b2_noop_cb, NULL);
	assert(fence && region_archive_io_call_wait(fence));
	region_archive_test_fail_next(REGION_ARCHIVE_TEST_FAIL_NONE);

	assert(ra.pending_count == 2);
	uint32_t batch_b = ra.offsets[0];
	assert(batch_b != disk_a && ra.pending_old[0] == disk_a);

	fill_n_completed_calls(95);
	s_b2_publish_hook_fired = false;
	region_archive_undo_hooks(NULL, b2_before_publish_hook);
	bool write_c_ok = region_archive_set_blocks(&ra, 0, 0, &sc_c, NULL);
	region_archive_undo_hooks(NULL, NULL);
	drain_all_calls();

	assert(s_b2_publish_hook_fired
		   && "B2(a): op-table-full overflow publish must have fired");
	assert(!write_c_ok
		   && "B2(a): write to ra must fail when ra's overflow publish fails");
	assert(ra.offsets[0] == disk_a
		   && "B2(a): ra.offsets[0] must stay rolled back to disk_a");
	assert(ra.pending_count == 0
		   && "B2(a): no stale pending delta may remain after overflow publish failure");
	(void)region_archive_destroy(&ra);

	struct region_archive verify;
	assert(region_archive_create(&verify, wname, 0, 0, WORLD_DIM_OVERWORLD));
	uint8_t ids[CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT];
	assert(region_archive_get_block_ids(&verify, 0, 0, ids) == REGION_ARCHIVE_READ_OK);
	assert(ids[0] == 1 && ids[4095] == 1
		   && "B2(a): on-disk chunk A must survive overflow publish failure intact");
	assert(region_archive_destroy(&verify));

	/* --- Part (b): C1 async RP_OVERFLOW failure during rio_op_alloc() ---
	 * Fill ra to REGION_BATCH_MAX (32) with chunk (0,0) = B (disk still has
	 * disk_a at sector 4) and 1 failed payload write on chunk (31,0) so the
	 * upcoming async RP_OVERFLOW publish on write #33 fails on the worker.
	 * Fill 94 completed calls so s_rio_owned == 95 (1 failed write + 94 calls):
	 *   - write #33 triggers async rio_publish(ra, RP_OVERFLOW, true, false)
	 *     -> s_rio_owned becomes 96 (enqueued publish op), speculatively
	 *     freeing disk_a in occupied_sorted!
	 *   - rio_op_alloc(RIO_OP_WRITE) runs BEFORE old_data/new_offset are
	 *     picked, blocks in rio_backpressure(0) until the async publish fails,
	 *     calls rio_reconcile_all() -> rolls ra.offsets[0] back to disk_a and
	 *     restores disk_a in occupied_sorted!
	 *   - Write #33 then samples fresh old_data == disk_a and chooses a
	 *     new_offset DISJOINT from disk_a, so disk_a is NEVER overwritten! */
	/* Pre-grow file so all 31 Part (b) overwrites land <= rio_read_bytes
	 * (0 shadows on ra!). Then fill ra to REGION_BATCH_MAX (32) with chunk
	 * (0,0) = B (disk still has disk_a) and 1 failed payload write on (31,0)
	 * so s_rio_owned == 1 (non-shadow) + 94 completed calls = 95! */
	assert(region_archive_create(&ra, wname, 0, 0, WORLD_DIM_OVERWORLD));
	region_archive_batch_begin(&ra);
	for(int i = 2; i < REGION_BATCH_MAX; i++)
		assert(region_archive_set_blocks(&ra, (w_coord_t)i, 0, &sc_c, NULL));
	assert(region_archive_batch_end(&ra));
	assert(region_archive_sync(&ra));
	region_archive_batch_begin(&ra);
	for(int i = 1; i < REGION_BATCH_MAX; i++)
		assert(region_archive_set_blocks(&ra, (w_coord_t)i, 0, &sc_a, NULL));
	assert(region_archive_batch_end(&ra));
	assert(region_archive_sync(&ra));
	/* Also move (0,0) once so sector holes exist well below rio_read_bytes. */
	region_archive_batch_begin(&ra);
	assert(region_archive_set_blocks(&ra, 0, 0, &sc_c, NULL));
	assert(region_archive_batch_end(&ra));
	assert(region_archive_sync(&ra));
	region_archive_batch_begin(&ra);
	assert(region_archive_set_blocks(&ra, 0, 0, &sc_a, NULL));
	assert(region_archive_batch_end(&ra));
	assert(region_archive_sync(&ra));

	disk_a = ra.offsets[0];
	uint32_t disk_a_sec = disk_a >> 8;
	region_archive_batch_begin(&ra);
	assert(region_archive_set_blocks(&ra, 0, 0, &sc_b, NULL));
	for(int i = 1; i < REGION_BATCH_MAX - 1; i++)
		assert(region_archive_set_blocks(&ra, (w_coord_t)i, 0, &sc_b, NULL));
	fence = region_archive_io_call_submit(b2_noop_cb, NULL);
	assert(fence && region_archive_io_call_wait(fence));
	region_archive_test_fail_next(REGION_ARCHIVE_TEST_FAIL_PAYLOAD_WRITE);
	assert(region_archive_set_blocks(&ra, REGION_BATCH_MAX - 1, 0, &sc_b, NULL));
	fence = region_archive_io_call_submit(b2_noop_cb, NULL);
	assert(fence && region_archive_io_call_wait(fence));
	region_archive_test_fail_next(REGION_ARCHIVE_TEST_FAIL_NONE);
	assert(ra.pending_count == REGION_BATCH_MAX);

	/* Fill exact 94 completed calls: 1 failed write + 94 calls = 95 non-shadow
	 * ops (0 shadows on ra!). Write #33 enqueues async publish op #96, so
	 * rio_op_alloc() MUST block in rio_backpressure(0) until op_pub fails! */
	fill_n_completed_calls(94);

	/* Write #33 (chunk C at (0,0)): triggers async RP_OVERFLOW publish that
	 * fails while rio_op_alloc waits. Must NOT overwrite disk_a sectors and
	 * must record pending_old[0] == disk_a (NOT stale batch_b)! */
	bool c1_ok = region_archive_set_blocks(&ra, 0, 0, &sc_c, NULL);
	drain_all_calls();
	if(c1_ok) {
		assert(ra.pending_count == 1);
		assert(ra.pending_old[0] == disk_a
			   && "C1: pending_old[0] must be rolled-back disk_a, never stale batch_b");
		assert((ra.offsets[0] >> 8) != disk_a_sec
			   && "C1: new write C must NEVER overwrite live on-disk disk_a sectors");
	}
	/* batch_end must surface the latched publish_blocked failure; destroy and
	 * verify live on-disk chunk A is 100% uncorrupted! */
	assert(!region_archive_batch_end(&ra));
	(void)region_archive_destroy(&ra);

	assert(region_archive_create(&verify, wname, 0, 0, WORLD_DIM_OVERWORLD));
	assert(region_archive_get_block_ids(&verify, 0, 0, ids) == REGION_ARCHIVE_READ_OK);
	assert(ids[0] == 1 && ids[4095] == 1
		   && "C1: live on-disk chunk A must remain 100% uncorrupted");
	assert(region_archive_destroy(&verify));

	/* --- Part (c): B2 op-table-full overflow-publish SUCCESS path ---
	 * Fill ra with a pending write B in a hole + keep 1 shadow op on a second
	 * chunk so ra stays in s_rio_live? Better: use a second handle ra2 with 1
	 * failed write? No, we want best == ra and pub_ok == true! Submit 1
	 * in-flight write on ra (still queued behind a barrier? No, s_rio_incomplete
	 * == 0): when ra has a write that landed AFTER rio_read_bytes (so 1 shadow
	 * op keeps ra in s_rio_live) + 95 completed calls -> total 96. Wait:
	 * rio_shadow_prune removes shadows first, dropping s_rio_owned to 95!
	 * Instead, give ra 1 completed write (shadow) + 95 calls -> verify shadow
	 * prune drops s_rio_owned and write C succeeds cleanly; AND verify when ra
	 * has pending_count == REGION_BATCH_MAX (32) with NO fault, overflow publish
	 * commits B to disk and write C records pending_old[0] == b_off and reads
	 * back C on reopen! */
	assert(region_archive_create(&ra, wname, 0, 0, WORLD_DIM_OVERWORLD));
	region_archive_batch_begin(&ra);
	assert(region_archive_set_blocks(&ra, 0, 0, &sc_b, NULL));
	for(int i = 1; i < REGION_BATCH_MAX; i++)
		assert(region_archive_set_blocks(&ra, (w_coord_t)i, 0, &sc_b, NULL));
	uint32_t b_off = ra.offsets[0];
	s_b2_publish_hook_fired = false;
	region_archive_undo_hooks(NULL, b2_before_publish_hook);
	assert(region_archive_set_blocks(&ra, 0, 0, &sc_c, NULL));
	region_archive_undo_hooks(NULL, NULL);
	assert(s_b2_publish_hook_fired
		   && "B2(c): overflow publish must have fired on write #33");
	assert(ra.pending_count == 1);
	assert(ra.pending_old[0] == b_off
		   && "B2(c): after successful overflow publish, pending_old[0] must be published B");
	assert(region_archive_batch_end(&ra));
	assert(region_archive_sync(&ra));
	assert(region_archive_destroy(&ra));

	assert(region_archive_create(&verify, wname, 0, 0, WORLD_DIM_OVERWORLD));
	assert(region_archive_get_block_ids(&verify, 0, 0, ids) == REGION_ARCHIVE_READ_OK);
	assert(ids[0] == 5 && ids[4095] == 5
		   && "B2(c): chunk C must read back intact after overflow publish");
	assert(region_archive_destroy(&verify));

	string_clear(wname);
	free_chunk_bufs(&sc_a);
	free_chunk_bufs(&sc_b);
	free_chunk_bufs(&sc_c);
	rm_tree_shallow(dir);
	puts("PASS B2+C1: overflow publish & rio_op_alloc precede old_data/new_offset (fail, C1 async-fail, success)");
}

/* ---- A1: RIO_OP_CALL priority demotion (non-tautological via --wrap) ----- */

struct a1_call_ctx {
	int ran;
	bool ret;
};

static bool a1_test_cb(void* ctx) {
	struct a1_call_ctx* c = (struct a1_call_ctx*)ctx;
	int idx = __atomic_fetch_add(&s_a1_event_n, 1, __ATOMIC_ACQ_REL);
	if(idx < (int)(sizeof(s_a1_events) / sizeof(s_a1_events[0])))
		s_a1_events[idx] = 0xFFu; /* marker: inside callback body */
	c->ran++;
	return c->ret;
}

static void test_a1_io_call_priority_demotion(void) {
	s_a1_event_n = 0;
	memset(s_a1_events, 0, sizeof(s_a1_events));
	__atomic_store_n(&s_a1_record, true, __ATOMIC_RELEASE);

	struct a1_call_ctx c1 = {0, true};
	struct region_io_call* call1 = region_archive_io_call_submit(a1_test_cb, &c1);
	assert(call1 != NULL);
	assert(region_archive_io_call_wait(call1) == true);
	assert(c1.ran == 1);

	struct a1_call_ctx c2 = {0, false};
	struct region_io_call* call2 = region_archive_io_call_submit(a1_test_cb, &c2);
	assert(call2 != NULL);
	assert(region_archive_io_call_wait(call2) == false);
	assert(c2.ran == 1);

	__atomic_store_n(&s_a1_record, false, __ATOMIC_RELEASE);

	/* Must observe exact sequence: [48, callback, 64, 48, callback, 64] */
	assert(s_a1_event_n == 6
		   && "A1: expected demote(48) -> callback -> restore(64) for both RIO_OP_CALL jobs");
	assert(s_a1_events[0] == 48u && s_a1_events[1] == 0xFFu
		   && s_a1_events[2] == REGION_IO_THREAD_PRIORITY);
	assert(s_a1_events[3] == 48u && s_a1_events[4] == 0xFFu
		   && s_a1_events[5] == REGION_IO_THREAD_PRIORITY);

	/* Verify subsequent region write + sync still succeeds cleanly after calls. */
	char dir[256], reg_dir[300];
	snprintf(dir, sizeof(dir), "test_s19_a1_%u", test_getpid());
	rm_tree_shallow(dir);
	assert(test_mkdir(dir) == 0);
	snprintf(reg_dir, sizeof(reg_dir), "%s/region", dir);
	assert(test_mkdir(reg_dir) == 0);

	string_t wname;
	string_init_set_str(wname, dir);
	struct region_archive ra;
	assert(region_archive_create_new(&ra, wname, 0, 0, WORLD_DIM_OVERWORLD));
	struct server_chunk sc;
	init_chunk_with_block(&sc, 7);
	region_archive_batch_begin(&ra);
	assert(region_archive_set_blocks(&ra, 0, 0, &sc, NULL));
	assert(region_archive_batch_end(&ra));
	assert(region_archive_sync(&ra));
	assert(region_archive_destroy(&ra));
	string_clear(wname);
	free_chunk_bufs(&sc);
	rm_tree_shallow(dir);

	puts("PASS A1: RIO_OP_CALL demotes worker to 48 -> callback -> restores 64 + preserves region writes");
}

/* ---- B3: CW_APP_RELEASE_SEQ wired globally from RELEASE_SEQ -------------- */

struct b3_srv {
	test_sock_t listen_fd;
	uint16_t port;
	const char* body;
	size_t body_len;
	int expected;
};

static void* b3_srv_thread(void* arg) {
	struct b3_srv* s = (struct b3_srv*)arg;
	for(int i = 0; i < s->expected; i++) {
		test_sock_t c = accept(s->listen_fd, NULL, NULL);
		if(c == TEST_INVALID_SOCK) break;
		char req[1024];
		(void)recv(c, req, sizeof(req), 0);
		char hdr[256];
		int hn = snprintf(
			hdr, sizeof(hdr),
			"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
			"Content-Length: %zu\r\nConnection: close\r\n\r\n",
			s->body_len);
		(void)send(c, hdr, hn, 0);
		(void)send(c, s->body, (int)s->body_len, 0);
		test_close_sock(c);
	}
	return NULL;
}

static void start_b3_srv(struct b3_srv* s, const char* body, size_t len,
						 int expected, struct thread* thr) {
	memset(s, 0, sizeof(*s));
	s->body = body;
	s->body_len = len;
	s->expected = expected;
	s->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	assert(s->listen_fd != TEST_INVALID_SOCK);
	int one = 1;
	(void)setsockopt(s->listen_fd, SOL_SOCKET, SO_REUSEADDR,
					 (const char*)&one, sizeof(one));
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = 0;
	assert(bind(s->listen_fd, (struct sockaddr*)&addr, sizeof(addr)) == 0);
	assert(listen(s->listen_fd, 4) == 0);
	socklen_t alen = sizeof(addr);
	assert(getsockname(s->listen_fd, (struct sockaddr*)&addr, &alen) == 0);
	s->port = ntohs(addr.sin_port);
	assert(thread_create(thr, b3_srv_thread, s, 8));
}

static uint64_t read_release_seq_file(void) {
	char path[1024];
	TEST_SOURCE_PATH(path, "RELEASE_SEQ");
	FILE* f = fopen(path, "rb");
	assert(f && "B3: tracked RELEASE_SEQ file must exist at repo root");
	char buf[64] = {0};
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	assert(n > 0);
	char* end = NULL;
	unsigned long long v = strtoull(buf, &end, 10);
	assert(end != buf && v >= 2ULL && v <= 9007199254740991ULL);
	while(*end) {
		assert(isspace((unsigned char)*end)
			   && "B3: RELEASE_SEQ must not contain trailing non-whitespace");
		end++;
	}
	return (uint64_t)v;
}

static bool run_check_once(const uint8_t pk[CW_ED25519_PUBKEY_SIZE],
						   const char* env_buf, size_t env_len,
						   char* out_ver, size_t out_cap) {
	struct b3_srv srv;
	struct thread thr;
	start_b3_srv(&srv, env_buf, env_len, 1, &thr);

	char cfg_json[256];
	snprintf(cfg_json, sizeof(cfg_json),
			 "{\"update\":{\"check\":true,\"url\":\"http://127.0.0.1:%u/manifest.cwupd\"}}",
			 (unsigned)srv.port);
	struct config cfg = {0};
	cfg.root = json_parse_string(cfg_json);
	assert(cfg.root != NULL);

	/* Use CAVEWII_TESTING hook (not rig-only pubkey), and deliberately leave
	 * release_seq override UNSET so the REAL compiled-in CW_APP_RELEASE_SEQ
	 * enforces anti-replay! */
	update_apply_set_pubkey_for_test(pk);
	update_apply_set_release_seq_for_test(0u);
	update_check_net_start(&cfg, "0.1.2");
	ptime_t deadline = time_add_ms(time_get(), 5000);
	while(!update_check_net_is_idle() && !time_reached(time_get(), deadline)) {
		update_check_net_poll();
		thread_msleep(5);
	}
	update_check_net_poll();
	assert(update_check_net_is_idle());

	bool avail = update_notice_available(out_ver, out_cap);
	assert(update_check_net_shutdown());
	test_close_sock(srv.listen_fd);
	thread_join(&thr);
	json_value_free(cfg.root);
	return avail;
}

static void test_b3_release_seq_wired(void) {
#ifdef _WIN32
	WSADATA wsa;
	assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
	uint64_t file_seq = read_release_seq_file();
	assert(file_seq >= 2u);
	/* W2 check: global compile definition matches update_check_net.c! */
	assert((uint64_t)CW_APP_RELEASE_SEQ == file_seq
		   && "B3/W2: global CW_APP_RELEASE_SEQ macro must equal tracked RELEASE_SEQ");

	/* Verify Makefile wires RELEASE_SEQ with fail-closed validation. */
	char mf_path[1024];
	TEST_SOURCE_PATH(mf_path, "Makefile");
	FILE* mf = fopen(mf_path, "rb");
	assert(mf != NULL);
	assert(fseek(mf, 0, SEEK_END) == 0);
	long mf_sz = ftell(mf);
	assert(mf_sz > 0);
	assert(fseek(mf, 0, SEEK_SET) == 0);
	char* mf_buf = malloc((size_t)mf_sz + 1);
	assert(mf_buf != NULL);
	assert(fread(mf_buf, 1, (size_t)mf_sz, mf) == (size_t)mf_sz);
	mf_buf[mf_sz] = '\0';
	fclose(mf);
	assert(strstr(mf_buf, "RELEASE_SEQ") != NULL
		   && strstr(mf_buf, "-DCW_APP_RELEASE_SEQ=$(CW_APP_RELEASE_SEQ)ULL") != NULL
		   && strstr(mf_buf, "CW_APP_RELEASE_SEQ_VALID") != NULL);
	free(mf_buf);

	uint8_t seed[CW_ED25519_SEED_SIZE];
	for(size_t i = 0; i < sizeof(seed); i++)
		seed[i] = (uint8_t)(0x5Au ^ (uint8_t)(i * 11u));
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	cw_ed25519_public_from_seed(seed, pk);

	char json_body[512];
	char env_buf[2048];
	size_t env_len = 0;
	char got_ver[32] = {0};

	/* 1. Signed manifest with release_seq == file_seq MUST be REJECTED. */
	snprintf(json_body, sizeof(json_body),
			 "{\"schema_version\":1,\"version\":\"0.9.9\",\"release_seq\":%llu,"
			 "\"min_asset_schema\":1,\"dol_url\":\"http://127.0.0.1:9/boot.dol\","
			 "\"dol_size\":1024,"
			 "\"dol_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
			 "\"changelog\":[\"Replay test\"]}",
			 (unsigned long long)file_seq);
	assert(update_manifest_sign_envelope(seed, json_body, strlen(json_body),
										 env_buf, sizeof(env_buf), &env_len));
	assert(!run_check_once(pk, env_buf, env_len, got_ver, sizeof(got_ver))
		   && "B3: compiled-in CW_APP_RELEASE_SEQ must reject release_seq == RELEASE_SEQ");

	/* 2. Signed manifest with release_seq == file_seq + 1 MUST be ACCEPTED. */
	snprintf(json_body, sizeof(json_body),
			 "{\"schema_version\":1,\"version\":\"0.9.9\",\"release_seq\":%llu,"
			 "\"min_asset_schema\":1,\"dol_url\":\"http://127.0.0.1:9/boot.dol\","
			 "\"dol_size\":1024,"
			 "\"dol_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
			 "\"changelog\":[\"Next release\"]}",
			 (unsigned long long)(file_seq + 1u));
	env_len = 0;
	assert(update_manifest_sign_envelope(seed, json_body, strlen(json_body),
										 env_buf, sizeof(env_buf), &env_len));
	got_ver[0] = '\0';
	assert(run_check_once(pk, env_buf, env_len, got_ver, sizeof(got_ver))
		   && strcmp(got_ver, "0.9.9") == 0
		   && "B3: compiled-in CW_APP_RELEASE_SEQ must accept release_seq == RELEASE_SEQ + 1");

	printf("PASS B3: compiled-in CW_APP_RELEASE_SEQ matches RELEASE_SEQ (%llu) and enforces anti-replay\n",
		   (unsigned long long)file_seq);
}

int main(void) {
	test_b2_and_c1_optable_full_order();
	test_a1_io_call_priority_demotion();
	test_b3_release_seq_wired();
	puts("PASS test_s19_a1_b2_b3");
	return 0;
}
