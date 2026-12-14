/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	Deterministic RED->GREEN regression tests for docs/audit_2026-12-07.md fixes:
	  T1: update_dol_header_valid() and wii_self_restart_dol_mem2_safe() reject
	      overlapping loaded sections & BSS (parity with
	      channel/forwarder/source/fwd_device.c:142,160) while accepting adjacent
	      non-overlapping ranges.
	  T2 (W6): failed boot.dol swap + failed rollback rename publishes an
	      honest rollback-failed error naming boot.dol.bak (never falsely
	      claiming "original boot.dol restored"), fresh-install swap failure
	      publishes "no boot.dol written", and successful rollback still
	      restores boot.dol and says so.
	  T3 (W7): wii_self_restart_hbc_stub_present() recognizes valid PPC branch +
	      HBC "STUBHAXX" header words and rejects zero/illegal opcodes, bad
	      magic, and NULL.
	  T4 (W13): cw_tel_publish_observer() lets pickup_row use slot 4 ONLY when
	      hb_state == CW_TEL_HB_EMPTY, preserving slot 4 for heartbeat fallback
	      across BOTH CW_TEL_HB_SENDING and CW_TEL_HB_FULL -> cw_tel_peek() ->
	      CW_TEL_HB_SENDING transitions, while keeping FLAKES row 17 protection
	      against save_path_io floods when the heartbeat lane is empty.
	  T5 (W2): update_apply_shutdown() waits past UPDATE_NET_SHUTDOWN_WAIT_MS
	      (600 ms) while an in-flight install swap is finishing (installing=true)
	      and returns true (clean, not abandoned) with boot.dol intact.
*/

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <process.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET test_sock_t;
#define TEST_SOCK_INVALID INVALID_SOCKET
#define test_sock_close(s) closesocket(s)
#define test_mkdir(p) _mkdir(p)
#define test_rmdir(p) _rmdir(p)
#define test_getpid() _getpid()
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int test_sock_t;
#define TEST_SOCK_INVALID (-1)
#define test_sock_close(s) close(s)
#define test_mkdir(p) mkdir(p, 0777)
#define test_rmdir(p) rmdir(p)
#define test_getpid() getpid()
#endif

#include "game/update_check.h"
#include "game/update_crypto.h"
#include "network/update_check_net.h"
#include "platform/hw_tel_ring.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "platform/wii_self_restart.h"

static void write_be32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void build_valid_dol(uint8_t* buf, size_t size, uint8_t fill_byte) {
	assert(size >= 0x300u);
	memset(buf, 0, 0x100u);
	memset(buf + 0x100u, fill_byte, size - 0x100u);
	uint32_t text_sz = (uint32_t)(size - 0x100u);
	write_be32(buf + 0x00u, 0x100u);      /* text0 file offset */
	write_be32(buf + 0x48u, 0x80004000u); /* text0 load addr */
	write_be32(buf + 0x90u, text_sz);     /* text0 size */
	write_be32(buf + 0xD8u, 0x80100000u); /* bss addr */
	write_be32(buf + 0xDCu, 0x4000u);     /* bss size */
	write_be32(buf + 0xE0u, 0x80004000u); /* entry */
}

/* ---- T1: Overlapping DOL section & BSS rejection ------------------------ */

static void test_dol_overlap_validation(void) {
	uint8_t hdr[256];
	const uint32_t file_size = 0x2000u;

	/* Base valid DOL: text0 [0x80004000..0x80005000), data0 [0x80005000..0x80005800),
	 * BSS [0x80005800..0x80006000) -- adjacent, strictly non-overlapping. */
	memset(hdr, 0, sizeof(hdr));
	write_be32(hdr + 0x00u, 0x100u);
	write_be32(hdr + 0x48u, 0x80004000u);
	write_be32(hdr + 0x90u, 0x1000u);
	/* data0 is section index 7 -> offsets 7*4, 0x48+7*4, 0x90+7*4 */
	write_be32(hdr + 7u * 4u, 0x1100u);
	write_be32(hdr + 0x48u + 7u * 4u, 0x80005000u);
	write_be32(hdr + 0x90u + 7u * 4u, 0x0800u);
	write_be32(hdr + 0xD8u, 0x80005800u);
	write_be32(hdr + 0xDCu, 0x0800u);
	write_be32(hdr + 0xE0u, 0x80004000u);
	const uintptr_t arena2_hi = 0x93400000u;
	assert(update_dol_header_valid(hdr, file_size));
	assert(wii_self_restart_dol_mem2_safe(hdr, sizeof(hdr), arena2_hi));

	/* Overlap: data0 starts 4 bytes inside text0 -> MUST reject in both! */
	uint8_t bad_sec[256];
	memcpy(bad_sec, hdr, sizeof(hdr));
	write_be32(bad_sec + 0x48u + 7u * 4u, 0x80004FFCu);
	assert(!update_dol_header_valid(bad_sec, file_size));
	assert(!wii_self_restart_dol_mem2_safe(bad_sec, sizeof(bad_sec), arena2_hi));

	/* Overlap: BSS starts 4 bytes inside data0 -> MUST reject in both! */
	uint8_t bad_bss[256];
	memcpy(bad_bss, hdr, sizeof(hdr));
	write_be32(bad_bss + 0xD8u, 0x800057FCu);
	assert(!update_dol_header_valid(bad_bss, file_size));
	assert(!wii_self_restart_dol_mem2_safe(bad_bss, sizeof(bad_bss), arena2_hi));

	/* Overlap: BSS wholly contained inside text0 -> MUST reject in both! */
	uint8_t bad_bss_in_text[256];
	memcpy(bad_bss_in_text, hdr, sizeof(hdr));
	write_be32(bad_bss_in_text + 0xD8u, 0x80004200u);
	write_be32(bad_bss_in_text + 0xDCu, 0x0100u);
	assert(!update_dol_header_valid(bad_bss_in_text, file_size));
	assert(!wii_self_restart_dol_mem2_safe(bad_bss_in_text,
										   sizeof(bad_bss_in_text), arena2_hi));

	puts("PASS T1: update_dol_header_valid and wii_self_restart_dol_mem2_safe reject overlapping sections & BSS");
}

/* ---- T2 (W6): Honest rollback-failed message ---------------------------- */

struct mini_http_srv {
	test_sock_t listen_fd;
	uint16_t port;
	const uint8_t* dol_body;
	size_t dol_len;
	volatile int stop;
	struct thread th;
};

static void send_all(test_sock_t fd, const uint8_t* buf, size_t len) {
	size_t off = 0;
	while(off < len) {
		int n = (int)send(fd, (const char*)(buf + off), (int)(len - off), 0);
		if(n <= 0)
			return;
		off += (size_t)n;
	}
}

static void* mini_http_thread(void* arg) {
	struct mini_http_srv* srv = (struct mini_http_srv*)arg;
	while(!srv->stop) {
		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(srv->listen_fd, &rfds);
		struct timeval tv = {0, 50000};
		int r = select((int)srv->listen_fd + 1, &rfds, NULL, NULL, &tv);
		if(r <= 0)
			continue;
		test_sock_t c = accept(srv->listen_fd, NULL, NULL);
		if(c == TEST_SOCK_INVALID)
			continue;
		char req[512];
		(void)recv(c, req, sizeof(req) - 1u, 0);
		char hdr[256];
		int hlen = snprintf(hdr, sizeof(hdr),
							"HTTP/1.0 200 OK\r\n"
							"Content-Length: %lu\r\n"
							"Connection: close\r\n\r\n",
							(unsigned long)srv->dol_len);
		send_all(c, (const uint8_t*)hdr, (size_t)hlen);
		send_all(c, srv->dol_body, srv->dol_len);
		test_sock_close(c);
	}
	return NULL;
}

static void mini_http_start(struct mini_http_srv* srv, const uint8_t* dol,
							size_t dol_len) {
	memset(srv, 0, sizeof(*srv));
	srv->dol_body = dol;
	srv->dol_len = dol_len;
	srv->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	assert(srv->listen_fd != TEST_SOCK_INVALID);
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = 0;
	assert(bind(srv->listen_fd, (struct sockaddr*)&addr, sizeof(addr)) == 0);
	assert(listen(srv->listen_fd, 4) == 0);
	socklen_t alen = sizeof(addr);
	assert(getsockname(srv->listen_fd, (struct sockaddr*)&addr, &alen) == 0);
	srv->port = ntohs(addr.sin_port);
	thread_create(&srv->th, mini_http_thread, srv, 1);
}

static void mini_http_stop(struct mini_http_srv* srv) {
	srv->stop = 1;
	thread_dispose(&srv->th, true);
	test_sock_close(srv->listen_fd);
}

static void write_bytes(const char* path, const void* data, size_t len) {
	FILE* f = fopen(path, "wb");
	assert(f != NULL);
	assert(fwrite(data, 1, len, f) == len);
	assert(fclose(f) == 0);
}

static bool file_matches(const char* path, const void* data, size_t len) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	uint8_t* tmp = (uint8_t*)malloc(len + 1u);
	assert(tmp != NULL);
	size_t n = fread(tmp, 1, len + 1u, f);
	fclose(f);
	bool eq = (n == len) && (memcmp(tmp, data, len) == 0);
	free(tmp);
	return eq;
}

static void clean_dir(const char* dir) {
	static const char* const names[] = {
		"boot.dol", "boot.dol.bak", "boot.dol.bak.tmp", "boot.dol.tmp",
		"boot.dol.prev", "meta.xml", "meta.xml.tmp", "meta.xml.prev",
	};
	char p[512];
	for(size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		snprintf(p, sizeof(p), "%s/%s", dir, names[i]);
		(void)remove(p);
	}
	(void)test_rmdir(dir);
}

static void test_w6_rollback_failure_message(void) {
	uint8_t old_dol[0x400];
	uint8_t new_dol[0x400];
	build_valid_dol(old_dol, sizeof(old_dol), 0x11u);
	build_valid_dol(new_dol, sizeof(new_dol), 0x22u);

	uint8_t sha[CW_SHA256_DIGEST_SIZE];
	cw_sha256(new_dol, sizeof(new_dol), sha);
	char sha_hex[65];
	static const char hx[] = "0123456789abcdef";
	for(size_t i = 0; i < CW_SHA256_DIGEST_SIZE; i++) {
		sha_hex[i * 2] = hx[sha[i] >> 4];
		sha_hex[i * 2 + 1] = hx[sha[i] & 0xF];
	}
	sha_hex[64] = '\0';

	struct mini_http_srv srv;
	mini_http_start(&srv, new_dol, sizeof(new_dol));

	struct update_manifest m;
	memset(&m, 0, sizeof(m));
	snprintf(m.version, sizeof(m.version), "0.9.9");
	snprintf(m.dol_url, sizeof(m.dol_url), "http://127.0.0.1:%u/boot.dol",
			 (unsigned)srv.port);
	snprintf(m.dol_sha256, sizeof(m.dol_sha256), "%s", sha_hex);
	m.dol_size = (uint32_t)sizeof(new_dol);

	char dir[128], p_dol[256], p_bak[256];
	snprintf(dir, sizeof(dir), "tmp_audit1207_w6_%d", (int)test_getpid());
	clean_dir(dir);
	assert(test_mkdir(dir) == 0);
	snprintf(p_dol, sizeof(p_dol), "%s/boot.dol", dir);
	snprintf(p_bak, sizeof(p_bak), "%s/boot.dol.bak", dir);

	uint8_t test_seed[CW_ED25519_SEED_SIZE];
	uint8_t test_pk[CW_ED25519_PUBKEY_SIZE];
	assert(cw_hex_decode(
		"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
		test_seed, sizeof(test_seed)));
	assert(cw_ed25519_public_from_seed(test_seed, test_pk));
	update_apply_set_pubkey_for_test(test_pk);

	/* Case A: BOTH swap AND rollback rename fail -> MUST NOT claim restored! */
	write_bytes(p_dol, old_dol, sizeof(old_dol));
	assert(update_check_net_shutdown());
	update_apply_set_home_dir_for_test(dir);
	update_apply_set_fault_for_test(UPDATE_FAULT_SWAP_AND_ROLLBACK_RENAME);
	assert(update_apply_start_manifest(&m));

	ptime_t deadline = time_add_ms(time_get(), 5000u);
	while(!update_apply_is_idle()) {
		update_apply_poll();
		assert(!time_reached(time_get(), deadline));
		thread_msleep(5);
	}
	struct update_apply_progress prog;
	assert(update_apply_status(&prog) == UPDATE_APPLY_ERR_IO);
	assert(strstr(prog.message, "restored") == NULL);
	assert(strstr(prog.message, "rollback failed") != NULL);
	assert(strstr(prog.message, "boot.dol.bak") != NULL);
	assert(file_matches(p_bak, old_dol, sizeof(old_dol)));

	/* Case B: swap fails, rollback rename succeeds -> DOES claim restored. */
	clean_dir(dir);
	assert(test_mkdir(dir) == 0);
	write_bytes(p_dol, old_dol, sizeof(old_dol));
	update_apply_set_fault_for_test(UPDATE_FAULT_SWAP_RENAME);
	assert(update_apply_start_manifest(&m));
	deadline = time_add_ms(time_get(), 5000u);
	while(!update_apply_is_idle()) {
		update_apply_poll();
		assert(!time_reached(time_get(), deadline));
		thread_msleep(5);
	}
	assert(update_apply_status(&prog) == UPDATE_APPLY_ERR_IO);
	assert(strstr(prog.message, "original boot.dol restored") != NULL);
	assert(file_matches(p_dol, old_dol, sizeof(old_dol)));

	/* Case C: fresh install (no existing boot.dol) swap fails -> honest msg. */
	clean_dir(dir);
	assert(test_mkdir(dir) == 0);
	update_apply_set_fault_for_test(UPDATE_FAULT_SWAP_RENAME);
	assert(update_apply_start_manifest(&m));
	deadline = time_add_ms(time_get(), 5000u);
	while(!update_apply_is_idle()) {
		update_apply_poll();
		assert(!time_reached(time_get(), deadline));
		thread_msleep(5);
	}
	assert(update_apply_status(&prog) == UPDATE_APPLY_ERR_IO);
	assert(strstr(prog.message, "restored") == NULL);
	assert(strstr(prog.message, "no boot.dol written") != NULL);

	update_apply_set_fault_for_test(UPDATE_FAULT_NONE);
	assert(update_check_net_shutdown());
	mini_http_stop(&srv);
	clean_dir(dir);
	puts("PASS T2 (W6): swap/rollback failure messages are honest for rollback-failed, restored, and fresh-install");
}

/* ---- T3 (W7): HBC STUBHAXX detector ------------------------------------- */

static void test_w7_hbc_stub_present(void) {
	const uint32_t valid[3] = {0x48000010u, 0x53545542u, 0x48415858u};
	const uint32_t zero_br[3] = {0x00000000u, 0x53545542u, 0x48415858u};
	const uint32_t illegal_op[3] = {0xFFFFFFFFu, 0x53545542u, 0x48415858u};
	const uint32_t bad_w1[3] = {0x48000010u, 0x53545543u, 0x48415858u};
	const uint32_t bad_w2[3] = {0x48000010u, 0x53545542u, 0x48415859u};
	assert(wii_self_restart_hbc_stub_present(valid));
	assert(!wii_self_restart_hbc_stub_present(zero_br));
	assert(!wii_self_restart_hbc_stub_present(illegal_op));
	assert(!wii_self_restart_hbc_stub_present(bad_w1));
	assert(!wii_self_restart_hbc_stub_present(bad_w2));
	assert(!wii_self_restart_hbc_stub_present(NULL));
	puts("PASS T3 (W7): wii_self_restart_hbc_stub_present validates PPC branch + STUBHAXX magic");
}

/* ---- T4 (W13): Heartbeat fallback slot preserved across FULL & SENDING -- */

static void test_w13_ring_hb_sending_slot_reserved(void) {
	struct cw_tel_ring q;
	memset(&q, 0, sizeof(q));

	const char* io = "{\"event\":\"save_path_io\",\"tick\":1}";
	const char* pk = "{\"event\":\"pickup_row\",\"tick\":2}";
	const char* hb1 = "{\"event\":\"heartbeat\",\"tick\":3}";
	const char* hb2 = "{\"event\":\"heartbeat\",\"tick\":4}";

	/* Case A: FULL -> pickup_row refused -> cw_tel_peek() FULL->SENDING ->
	 * second heartbeat falls back to slot 4 without drop! */
	for(int i = 0; i < 3; i++)
		assert(cw_tel_publish_observer(&q, io));
	assert(!cw_tel_publish_observer(&q, io));
	assert(cw_tel_publish_hb(&q, hb1));
	assert(__atomic_load_n(&q.hb_state, __ATOMIC_ACQUIRE) == CW_TEL_HB_FULL);

	/* While hb_state == CW_TEL_HB_FULL, pickup_row MUST NOT steal slot 4. */
	assert(!cw_tel_publish_observer(&q, pk));

	/* Consumer peeks hb1 first, transitioning FULL -> SENDING without freeing
	 * any FIFO slot. */
	const char* peeked = cw_tel_peek(&q);
	assert(peeked && strstr(peeked, "\"tick\":3") != NULL);
	assert(__atomic_load_n(&q.hb_state, __ATOMIC_ACQUIRE) == CW_TEL_HB_SENDING);

	/* Under CW_TEL_HB_SENDING, pickup_row is also refused, and hb2 falls back
	 * cleanly into slot 4 with zero heartbeat drops. */
	assert(!cw_tel_publish_observer(&q, pk));
	uint32_t drops_before_hb = __atomic_load_n(&q.drops, __ATOMIC_RELAXED);
	assert(cw_tel_publish_hb(&q, hb2));
	assert(__atomic_load_n(&q.drops, __ATOMIC_RELAXED) == drops_before_hb);

	/* Finish sending hb1 (pop transitions SENDING -> EMPTY), then drain FIFO
	 * and verify hb2 is intact. */
	cw_tel_pop(&q);
	assert(__atomic_load_n(&q.hb_state, __ATOMIC_ACQUIRE) == CW_TEL_HB_EMPTY);
	bool saw_hb2 = false;
	const char* line = NULL;
	while((line = cw_tel_fifo_peek(&q)) != NULL) {
		if(strstr(line, "\"tick\":4") != NULL)
			saw_hb2 = true;
		cw_tel_pop(&q);
	}
	assert(saw_hb2);

	/* Case B: when hb_state == CW_TEL_HB_EMPTY, pickup_row STILL survives a
	 * save_path_io flood by using slot 4 (FLAKES row 17 preserved). */
	for(int i = 0; i < 3; i++)
		assert(cw_tel_publish_observer(&q, io));
	assert(!cw_tel_publish_observer(&q, io));
	assert(cw_tel_publish_observer(&q, pk));

	puts("PASS T4 (W13): pickup_row preserves slot 4 across CW_TEL_HB_FULL and CW_TEL_HB_SENDING");
}

/* ---- T5 (W2): Shutdown waits cleanly past 600 ms while installing ------- */

static void test_w2_shutdown_waits_for_installing_swap(void) {
	uint8_t old_dol[0x400];
	uint8_t new_dol[0x400];
	build_valid_dol(old_dol, sizeof(old_dol), 0x33u);
	build_valid_dol(new_dol, sizeof(new_dol), 0x44u);

	uint8_t sha[CW_SHA256_DIGEST_SIZE];
	cw_sha256(new_dol, sizeof(new_dol), sha);
	char sha_hex[65];
	static const char hx[] = "0123456789abcdef";
	for(size_t i = 0; i < CW_SHA256_DIGEST_SIZE; i++) {
		sha_hex[i * 2] = hx[sha[i] >> 4];
		sha_hex[i * 2 + 1] = hx[sha[i] & 0xF];
	}
	sha_hex[64] = '\0';

	uint8_t test_seed[CW_ED25519_SEED_SIZE];
	uint8_t test_pk[CW_ED25519_PUBKEY_SIZE];
	assert(cw_hex_decode(
		"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
		test_seed, sizeof(test_seed)));
	assert(cw_ed25519_public_from_seed(test_seed, test_pk));

	struct mini_http_srv srv;
	mini_http_start(&srv, new_dol, sizeof(new_dol));

	struct update_manifest m;
	memset(&m, 0, sizeof(m));
	snprintf(m.version, sizeof(m.version), "0.9.9");
	snprintf(m.dol_url, sizeof(m.dol_url), "http://127.0.0.1:%u/boot.dol",
			 (unsigned)srv.port);
	snprintf(m.dol_sha256, sizeof(m.dol_sha256), "%s", sha_hex);
	m.dol_size = (uint32_t)sizeof(new_dol);

	char dir[128], p_dol[256];
	snprintf(dir, sizeof(dir), "tmp_audit1207_w2_%d", (int)test_getpid());
	clean_dir(dir);
	assert(test_mkdir(dir) == 0);
	snprintf(p_dol, sizeof(p_dol), "%s/boot.dol", dir);
	write_bytes(p_dol, old_dol, sizeof(old_dol));

	assert(update_check_net_shutdown());
	update_apply_set_pubkey_for_test(test_pk);
	update_apply_set_home_dir_for_test(dir);
	update_apply_set_fault_for_test(UPDATE_FAULT_NONE);
	/* 1200 ms > UPDATE_NET_SHUTDOWN_WAIT_MS (600 ms): once the 1 KiB loopback
	 * download+verify+swap finishes (~5 ms) with installing=true, the worker
	 * sleeps 1200 ms in finish: before setting h->done=true. If installing=true
	 * were not honored (using the 600 ms non-install timeout), shutdown would
	 * abandon at 600 ms and return false; with the 15 s install wait, it waits
	 * cleanly (>700 ms) and returns true. */
	update_apply_set_finish_delay_ms_for_test(1200u);
	assert(update_apply_start_manifest(&m));

	/* Wait deterministically until the swap has committed new_dol to boot.dol
	 * (proving h->installing == true and the worker is inside finish:'s 1200 ms
	 * delay window) rather than assuming a fixed sleep under -j4 load. */
	ptime_t wait_swap = time_add_ms(time_get(), 5000u);
	while(!file_matches(p_dol, new_dol, sizeof(new_dol))) {
		assert(!time_reached(time_get(), wait_swap));
		thread_msleep(5);
	}
	update_apply_poll();
	assert(!update_apply_is_idle());

	ptime_t t0 = time_get();
	bool clean = update_apply_shutdown();
	double elapsed_ms = time_diff_ms(t0, time_get());
	assert(clean);
	assert(elapsed_ms >= 700.0);
	assert(file_matches(p_dol, new_dol, sizeof(new_dol)));

	update_apply_set_finish_delay_ms_for_test(0u);
	mini_http_stop(&srv);
	clean_dir(dir);
	printf("PASS T5 (W2): update_apply_shutdown waited cleanly %.0f ms (>600 ms) for installing worker\n",
		   elapsed_ms);
}

int main(void) {
#ifdef _WIN32
	WSADATA wsa;
	assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
	test_dol_overlap_validation();
	test_w6_rollback_failure_message();
	test_w7_hbc_stub_present();
	test_w13_ring_hb_sending_slot_reserved();
	test_w2_shutdown_waits_for_installing_swap();
#ifdef _WIN32
	WSACleanup();
#endif
	puts("test_audit_1207_fixes: ALL PASS");
	return 0;
}
