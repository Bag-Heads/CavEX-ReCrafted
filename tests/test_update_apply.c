/*
	Copyright (c) 2026 CaveWii_v2 contributors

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

/* Loopback TCP & filesystem safety tests for the Wii-safe GitHub autoupdater
 * (U3):
 *  - Wii DOL binary header validator (valid + malformed/OOB/non-RAM/non-text)
 *  - Fail-closed unprovisioned (all-zero & zero-seed) pubkey hides apply
 *  - End-to-end signed CWUPD1 manifest (4-part 0.1.2.1) + DOL + meta.xml swap
 *  - SHA-256 mismatch & valid-SHA-non-DOL rejection
 *  - Mid-download cancel wakes worker in <= 800 ms via 250 ms recv slices
 *  - Slow-drip progress (> stall timeout total) succeeds vs true stall fails
 *  - Simulated between-renames fault automatically rolls back boot.dol
 *  - Boot cleanup removes stale .tmp files and recovers boot.dol.prev */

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
#include <sys/time.h>
#include <unistd.h>
typedef int test_sock_t;
#define TEST_SOCK_INVALID (-1)
#define test_sock_close(s) close(s)
#define test_mkdir(p) mkdir(p, 0777)
#define test_rmdir(p) rmdir(p)
#define test_getpid() getpid()
#endif

#include "config.h"
#include "game/update_check.h"
#include "game/update_crypto.h"
#include "network/update_check_net.h"
#include "platform/thread.h"
#include "platform/time.h"

/* ---- Helpers: synthetic valid Wii DOL & temp fixture files -------------- */

static void write_be32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void build_valid_dol(uint8_t* buf, size_t size, uint8_t fill_byte) {
	assert(size >= 0x140u);
	memset(buf, 0, 0x100u);
	memset(buf + 0x100u, fill_byte, size - 0x100u);
	uint32_t text_sz = (uint32_t)(size - 0x100u);
	write_be32(buf + 0x00u, 0x100u);      /* text0 file offset */
	write_be32(buf + 0x48u, 0x80004000u); /* text0 MEM1 load addr */
	write_be32(buf + 0x90u, text_sz);     /* text0 size */
	write_be32(buf + 0xD8u, 0x80100000u); /* bss addr */
	write_be32(buf + 0xDCu, 0x4000u);     /* bss size */
	write_be32(buf + 0xE0u, 0x80004000u); /* entry point */
}

static void write_file_bytes(const char* path, const void* data, size_t len) {
	FILE* f = fopen(path, "wb");
	assert(f != NULL);
	assert(fwrite(data, 1, len, f) == len);
	assert(fclose(f) == 0);
}

static bool read_file_equals(const char* path, const void* expected,
							 size_t exp_len) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	uint8_t* buf = (uint8_t*)malloc(exp_len + 1u);
	assert(buf != NULL);
	size_t n = fread(buf, 1, exp_len + 1u, f);
	fclose(f);
	bool eq = (n == exp_len) && (memcmp(buf, expected, exp_len) == 0);
	free(buf);
	return eq;
}

static bool file_exists(const char* path) {
	struct stat st;
	return stat(path, &st) == 0;
}

static void make_temp_dir(char* out, size_t cap, const char* tag) {
	snprintf(out, cap, "tmp_upd_%s_%d", tag, (int)test_getpid());
	(void)test_mkdir(out);
}

static void clean_temp_dir(const char* dir) {
	static const char* const names[] = {
		"boot.dol",     "boot.dol.bak", "boot.dol.bak.tmp", "boot.dol.tmp",
		"boot.dol.prev", "meta.xml",    "meta.xml.tmp",     "meta.xml.prev",
	};
	char p[512];
	for(size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		snprintf(p, sizeof(p), "%s/%s", dir, names[i]);
		(void)remove(p);
	}
	(void)test_rmdir(dir);
}

static void make_test_keypair(uint8_t seed[CW_ED25519_SEED_SIZE],
							  uint8_t pk[CW_ED25519_PUBKEY_SIZE]) {
	assert(cw_hex_decode(
		"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
		seed, CW_ED25519_SEED_SIZE));
	assert(cw_ed25519_public_from_seed(seed, pk));
}

/* ---- Multi-route loopback HTTP server fixture --------------------------- */

struct http_route {
	const char* path;
	const uint8_t* body;
	size_t body_len;
	unsigned drip_chunks;       /* 0 = send whole response immediately */
	unsigned drip_delay_ms;     /* delay between chunks */
	unsigned stall_after_bytes; /* >0 = send N bytes then stall until stop */
	bool keep_alive_after_body; /* HTTP/1.1 keep-alive hold after full body */
};

struct mock_server {
	test_sock_t listen_sock;
	uint16_t port;
	struct http_route routes[4];
	size_t route_count;
	struct thread thread;
	struct thread_mutex lock;
	bool stop;
	bool client_connected;
};

static bool send_all(test_sock_t sock, const uint8_t* data, size_t len) {
	size_t off = 0;
	while(off < len) {
#ifdef _WIN32
		int w = send(sock, (const char*)(data + off), (int)(len - off), 0);
#else
		int w = (int)send(sock, data + off, len - off, 0);
#endif
		if(w <= 0)
			return false;
		off += (size_t)w;
	}
	return true;
}

static bool server_is_stopping(struct mock_server* s) {
	thread_mutex_lock(&s->lock);
	bool st = s->stop;
	thread_mutex_unlock(&s->lock);
	return st;
}

static void* mock_server_thread(void* arg) {
	struct mock_server* s = (struct mock_server*)arg;
	while(!server_is_stopping(s)) {
		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(s->listen_sock, &rfds);
		struct timeval tv = {.tv_sec = 0, .tv_usec = 20000};
#ifdef _WIN32
		int sel = select(0, &rfds, NULL, NULL, &tv);
#else
		int sel = select(s->listen_sock + 1, &rfds, NULL, NULL, &tv);
#endif
		if(sel <= 0)
			continue;

		test_sock_t c = accept(s->listen_sock, NULL, NULL);
		if(c == TEST_SOCK_INVALID)
			continue;

		thread_mutex_lock(&s->lock);
		s->client_connected = true;
		thread_mutex_unlock(&s->lock);

		char req[1024];
		size_t got = 0;
		while(got + 1 < sizeof(req)) {
#ifdef _WIN32
			int r = recv(c, req + got, (int)(sizeof(req) - 1 - got), 0);
#else
			int r = (int)recv(c, req + got, sizeof(req) - 1 - got, 0);
#endif
			if(r <= 0)
				break;
			got += (size_t)r;
			req[got] = '\0';
			if(strstr(req, "\r\n\r\n") != NULL)
				break;
		}
		req[got] = '\0';

		struct http_route match;
		bool has_match = false;
		if(strncmp(req, "GET ", 4) == 0) {
			const char* ps = req + 4;
			const char* pe = strchr(ps, ' ');
			if(pe) {
				size_t plen = (size_t)(pe - ps);
				thread_mutex_lock(&s->lock);
				for(size_t i = 0; i < s->route_count; i++) {
					if(strlen(s->routes[i].path) == plen
					   && memcmp(s->routes[i].path, ps, plen) == 0) {
						match = s->routes[i];
						has_match = true;
						break;
					}
				}
				thread_mutex_unlock(&s->lock);
			}
		}

		if(!has_match) {
			static const char r404[] = "HTTP/1.0 404 Not Found\r\n\r\nnope";
			(void)send_all(c, (const uint8_t*)r404, sizeof(r404) - 1u);
		} else {
			char hdr[256];
			int hn = snprintf(hdr, sizeof(hdr),
							  "HTTP/1.%c 200 OK\r\n"
							  "Content-Length: %u\r\n"
							  "Connection: %s\r\n\r\n",
							  match.keep_alive_after_body ? '1' : '0',
							  (unsigned)match.body_len,
							  match.keep_alive_after_body ? "keep-alive"
														  : "close");
			if(send_all(c, (const uint8_t*)hdr, (size_t)hn)) {
				if(match.stall_after_bytes > 0) {
					size_t pre = match.stall_after_bytes;
					if(pre > match.body_len)
						pre = match.body_len;
					(void)send_all(c, match.body, pre);
					/* Stall until test stops server or client closes. */
					ptime_t end = time_add_ms(time_get(), 5000u);
					while(!server_is_stopping(s)
						  && !time_reached(time_get(), end)) {
						thread_msleep(20);
					}
				} else if(match.drip_chunks > 1) {
					size_t off = 0;
					size_t step = match.body_len / match.drip_chunks;
					if(step == 0)
						step = 1;
					while(off < match.body_len && !server_is_stopping(s)) {
						size_t n = match.body_len - off;
						if(n > step)
							n = step;
						if(!send_all(c, match.body + off, n))
							break;
						off += n;
						if(off < match.body_len && match.drip_delay_ms > 0)
							thread_msleep(match.drip_delay_ms);
					}
				} else {
					(void)send_all(c, match.body, match.body_len);
					if(match.keep_alive_after_body) {
						ptime_t end = time_add_ms(time_get(), 3000u);
						while(!server_is_stopping(s)
							  && !time_reached(time_get(), end)) {
							thread_msleep(20);
						}
					}
				}
			}
		}
		test_sock_close(c);
	}
	return NULL;
}

static void mock_server_start(struct mock_server* s) {
	s->listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	assert(s->listen_sock != TEST_SOCK_INVALID);
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = 0;
	assert(bind(s->listen_sock, (struct sockaddr*)&addr, sizeof(addr)) == 0);
	assert(listen(s->listen_sock, 8) == 0);
	socklen_t alen = sizeof(addr);
	assert(getsockname(s->listen_sock, (struct sockaddr*)&addr, &alen) == 0);
	s->port = ntohs(addr.sin_port);
	s->stop = false;
	s->client_connected = false;
	assert(thread_mutex_init(&s->lock));
	assert(thread_create(&s->thread, mock_server_thread, s, 32));
}

static void mock_server_stop(struct mock_server* s) {
	thread_mutex_lock(&s->lock);
	s->stop = true;
	thread_mutex_unlock(&s->lock);
	thread_join(&s->thread);
	test_sock_close(s->listen_sock);
	thread_mutex_destroy(&s->lock);
}

static bool wait_check_idle(unsigned timeout_ms) {
	ptime_t deadline = time_add_ms(time_get(), timeout_ms);
	while(!update_check_net_is_idle()) {
		update_check_net_poll();
		if(update_check_net_is_idle())
			return true;
		if(time_reached(time_get(), deadline))
			return false;
		thread_msleep(5);
	}
	return true;
}

static bool wait_apply_idle(unsigned timeout_ms) {
	ptime_t deadline = time_add_ms(time_get(), timeout_ms);
	while(!update_apply_is_idle()) {
		update_apply_poll();
		if(update_apply_is_idle())
			return true;
		if(time_reached(time_get(), deadline))
			return false;
		thread_msleep(5);
	}
	return true;
}

/* ---- Test 1: Wii DOL header validator ----------------------------------- */

static void test_dol_header_validation(void) {
	uint8_t dol[512];
	build_valid_dol(dol, sizeof(dol), 0x42u);
	assert(update_dol_header_valid(dol, sizeof(dol)));

	/* HTML / random garbage must fail. */
	uint8_t html[512];
	memset(html, '<', sizeof(html));
	assert(!update_dol_header_valid(html, sizeof(html)));

	/* Section overlapping 0x100 header fails. */
	uint8_t bad[512];
	memcpy(bad, dol, sizeof(dol));
	write_be32(bad + 0x00u, 0x80u);
	assert(!update_dol_header_valid(bad, sizeof(bad)));

	/* Section past EOF fails. */
	memcpy(bad, dol, sizeof(dol));
	write_be32(bad + 0x90u, 1024u);
	assert(!update_dol_header_valid(bad, sizeof(bad)));

	/* Load address outside MEM1/MEM2 fails. */
	memcpy(bad, dol, sizeof(dol));
	write_be32(bad + 0x48u, 0x00004000u);
	assert(!update_dol_header_valid(bad, sizeof(bad)));

	/* Load address in Wii exception-vector region (< 0x80003100) fails. */
	memcpy(bad, dol, sizeof(dol));
	write_be32(bad + 0x48u, 0x80001000u);
	write_be32(bad + 0xE0u, 0x80001000u);
	assert(!update_dol_header_valid(bad, sizeof(bad)));

	/* Entry point outside any loaded text section fails. */
	memcpy(bad, dol, sizeof(dol));
	write_be32(bad + 0xE0u, 0x80080000u);
	assert(!update_dol_header_valid(bad, sizeof(bad)));

	/* Zero text sections fails. */
	memcpy(bad, dol, sizeof(dol));
	write_be32(bad + 0x90u, 0u);
	assert(!update_dol_header_valid(bad, sizeof(bad)));

	/* Unaligned entry point fails. */
	memcpy(bad, dol, sizeof(dol));
	write_be32(bad + 0xE0u, 0x80004002u);
	assert(!update_dol_header_valid(bad, sizeof(bad)));
}

/* ---- Test 2: Provisioned default key + unprovisioned keys fail closed --- */

static void test_unprovisioned_key_fails_closed(void) {
	update_check_net_shutdown();

	/* Compiled-in release public key must be provisioned and safe. */
	update_apply_set_pubkey_for_test(NULL);
	assert(update_apply_is_provisioned());

	struct update_manifest m;
	memset(&m, 0, sizeof(m));
	snprintf(m.version, sizeof(m.version), "0.1.3");
	snprintf(m.dol_url, sizeof(m.dol_url), "http://127.0.0.1:9/boot.dol");
	m.dol_size = 512u;
	memset(m.dol_sha256, 'a', 64u);

	/* Explicit all-zero public key must fail closed and hide apply. */
	uint8_t all_zero_pk[CW_ED25519_PUBKEY_SIZE];
	memset(all_zero_pk, 0, sizeof(all_zero_pk));
	update_apply_set_pubkey_for_test(all_zero_pk);
	assert(!update_apply_is_provisioned());
	assert(!update_apply_start_manifest(&m));
	assert(update_apply_status(NULL) == UPDATE_APPLY_ERR_UNAVAILABLE);

	/* Zero-seed public key (publicly known private key = 0x00*32) rejected. */
	uint8_t zero_seed[CW_ED25519_SEED_SIZE];
	uint8_t zero_seed_pk[CW_ED25519_PUBKEY_SIZE];
	memset(zero_seed, 0, sizeof(zero_seed));
	assert(cw_ed25519_public_from_seed(zero_seed, zero_seed_pk));
	update_apply_set_pubkey_for_test(zero_seed_pk);
	assert(!update_apply_is_provisioned());
	assert(!update_apply_start_manifest(&m));
	assert(update_apply_status(NULL) == UPDATE_APPLY_ERR_UNAVAILABLE);

	/* dol_size == 0 must be rejected up front even when pubkey is provisioned. */
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);
	update_apply_set_pubkey_for_test(pk);
	m.dol_size = 0u;
	assert(!update_apply_start_manifest(&m));
	assert(update_apply_status(NULL) == UPDATE_APPLY_ERR_UNAVAILABLE);
	update_apply_set_pubkey_for_test(NULL);
}

/* ---- Test 3: End-to-end signed manifest + DOL + meta.xml install -------- */

static void test_e2e_signed_install_with_meta_xml(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);

	char dir[128];
	make_temp_dir(dir, sizeof(dir), "e2e");
	char p_dol[256], p_bak[256], p_meta[256], p_tmp[256], p_prev[256];
	snprintf(p_dol, sizeof(p_dol), "%s/boot.dol", dir);
	snprintf(p_bak, sizeof(p_bak), "%s/boot.dol.bak", dir);
	snprintf(p_meta, sizeof(p_meta), "%s/meta.xml", dir);
	snprintf(p_tmp, sizeof(p_tmp), "%s/boot.dol.tmp", dir);
	snprintf(p_prev, sizeof(p_prev), "%s/boot.dol.prev", dir);

	uint8_t old_dol[512];
	uint8_t new_dol[1024];
	build_valid_dol(old_dol, sizeof(old_dol), 0x11u);
	build_valid_dol(new_dol, sizeof(new_dol), 0x22u);
	static const char old_meta[] = "<app><version>0.1.2</version></app>\n";
	static const char new_meta[] = "<app><version>0.1.2.1</version></app>\n";
	write_file_bytes(p_dol, old_dol, sizeof(old_dol));
	write_file_bytes(p_meta, old_meta, sizeof(old_meta) - 1u);

	uint8_t dol_sha[32], meta_sha[32];
	char dol_sha_hex[65], meta_sha_hex[65];
	assert(cw_sha256(new_dol, sizeof(new_dol), dol_sha));
	cw_hex_encode(dol_sha, 32u, dol_sha_hex);
	assert(cw_sha256(new_meta, sizeof(new_meta) - 1u, meta_sha));
	cw_hex_encode(meta_sha, 32u, meta_sha_hex);

	struct mock_server srv;
	memset(&srv, 0, sizeof(srv));
	char manifest_env[2048];
	size_t manifest_env_len = 0;

	/* Start server first to learn ephemeral port, then populate routes. */
	mock_server_start(&srv);

	char manifest_json[1536];
	int jn = snprintf(
		manifest_json, sizeof(manifest_json),
		"{"
		"\"schema_version\":1,\"release_seq\":2,\"version\":\"0.1.2.1\","
		"\"changelog\":[\"Hotfix 1\",\"HBC-safe swap\"],"
		"\"dol_url\":\"http://127.0.0.1:%u/boot.dol\","
		"\"dol_size\":%u,"
		"\"dol_sha256\":\"%s\","
		"\"meta_xml_url\":\"http://127.0.0.1:%u/meta.xml\","
		"\"meta_xml_sha256\":\"%s\","
		"\"min_asset_schema\":1"
		"}",
		(unsigned)srv.port, (unsigned)sizeof(new_dol), dol_sha_hex,
		(unsigned)srv.port, meta_sha_hex);
	assert(jn > 0 && (size_t)jn < sizeof(manifest_json));
	assert(update_manifest_sign_envelope(seed, manifest_json, (size_t)jn,
										 manifest_env, sizeof(manifest_env),
										 &manifest_env_len));

	thread_mutex_lock(&srv.lock);
	srv.routes[0] = (struct http_route) {"/manifest.cwupd",
										 (const uint8_t*)manifest_env,
										 manifest_env_len, 0, 0, 0, false};
	/* Serve /boot.dol with HTTP/1.1 keep-alive to prove we stop cleanly once
	 * Content-Length bytes arrive instead of stalling for 20 s! */
	srv.routes[1] = (struct http_route) {"/boot.dol", new_dol, sizeof(new_dol),
										 0, 0, 0, true};
	srv.routes[2] = (struct http_route) {
		"/meta.xml", (const uint8_t*)new_meta, sizeof(new_meta) - 1u, 0, 0, 0,
		false};
	static const char spoofed_unsigned[] = "{\"version\":\"9.9.9\"}";
	srv.routes[3] = (struct http_route) {
		"/unsigned.json", (const uint8_t*)spoofed_unsigned,
		sizeof(spoofed_unsigned) - 1u, 0, 0, 0, false};
	srv.route_count = 4;
	thread_mutex_unlock(&srv.lock);

	update_check_net_shutdown();
	update_apply_set_pubkey_for_test(pk);
	update_apply_set_home_dir_for_test(dir);
	update_apply_set_release_seq_for_test(1u);
	update_apply_set_asset_schema_for_test(1u);
	update_apply_set_stall_timeout_for_test(0u);
	update_apply_set_fault_for_test(UPDATE_FAULT_NONE);

	char cfg_json[256];
	snprintf(cfg_json, sizeof(cfg_json),
			 "{\"update\":{\"check\":true,\"url\":\"http://127.0.0.1:%u/"
			 "manifest.cwupd\"}}",
			 (unsigned)srv.port);
	struct config cfg;
	memset(&cfg, 0, sizeof(cfg));
	cfg.root = json_parse_string(cfg_json);
	assert(cfg.root != NULL);

	update_check_net_start(&cfg, "0.1.2");
	assert(wait_check_idle(5000u));

	struct update_manifest m;
	assert(update_notice_get_manifest(&m));
	assert(strcmp(m.version, "0.1.2.1") == 0);
	assert(m.changelog_count == 2u);
	assert(m.has_meta_xml);
	assert(update_apply_available());

	assert(update_apply_request_start());
	assert(wait_apply_idle(5000u));
	assert(update_apply_status(NULL) == UPDATE_APPLY_DONE_RESTART);

	assert(read_file_equals(p_dol, new_dol, sizeof(new_dol)));
	assert(read_file_equals(p_bak, old_dol, sizeof(old_dol)));
	assert(read_file_equals(p_meta, new_meta, sizeof(new_meta) - 1u));
	assert(!file_exists(p_tmp));
	assert(!file_exists(p_prev));

	/* With a provisioned pubkey, an unsigned legacy JSON MITM response MUST NOT
	 * publish a spoofed update banner! */
	update_check_net_shutdown();
	config_destroy(&cfg);
	snprintf(cfg_json, sizeof(cfg_json),
			 "{\"update\":{\"check\":true,\"url\":\"http://127.0.0.1:%u/"
			 "unsigned.json\"}}",
			 (unsigned)srv.port);
	memset(&cfg, 0, sizeof(cfg));
	cfg.root = json_parse_string(cfg_json);
	assert(cfg.root != NULL);
	update_check_net_start(&cfg, "0.1.2");
	assert(wait_check_idle(5000u));
	assert(!update_notice_available(NULL, 0));

	mock_server_stop(&srv);
	update_check_net_shutdown();
	config_destroy(&cfg);
	clean_temp_dir(dir);
}

/* ---- Test 4: Bad hash & valid-hash-non-DOL binary rejected -------------- */

static void test_bad_hash_and_invalid_dol_rejected(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);

	char dir[128];
	make_temp_dir(dir, sizeof(dir), "bad");
	char p_dol[256], p_tmp[256];
	snprintf(p_dol, sizeof(p_dol), "%s/boot.dol", dir);
	snprintf(p_tmp, sizeof(p_tmp), "%s/boot.dol.tmp", dir);

	uint8_t old_dol[512];
	build_valid_dol(old_dol, sizeof(old_dol), 0x11u);
	write_file_bytes(p_dol, old_dol, sizeof(old_dol));

	/* Case A: valid DOL bytes on server, wrong SHA-256 in manifest. */
	uint8_t srv_dol[512];
	build_valid_dol(srv_dol, sizeof(srv_dol), 0x33u);

	/* Case B: non-DOL HTML garbage WITH matching SHA-256 -> DOL header gate catches it! */
	uint8_t html_junk[512];
	memset(html_junk, '<', sizeof(html_junk));
	uint8_t junk_sha[32];
	char junk_sha_hex[65];
	assert(cw_sha256(html_junk, sizeof(html_junk), junk_sha));
	cw_hex_encode(junk_sha, 32u, junk_sha_hex);

	struct mock_server srv;
	memset(&srv, 0, sizeof(srv));
	srv.routes[0] = (struct http_route) {"/badhash.dol", srv_dol,
										 sizeof(srv_dol), 0, 0, 0, false};
	srv.routes[1] = (struct http_route) {"/junk.dol", html_junk,
										 sizeof(html_junk), 0, 0, 0, false};
	srv.route_count = 2;
	mock_server_start(&srv);

	update_check_net_shutdown();
	update_apply_set_pubkey_for_test(pk);
	update_apply_set_home_dir_for_test(dir);
	update_apply_set_stall_timeout_for_test(0u);
	update_apply_set_fault_for_test(UPDATE_FAULT_NONE);

	struct update_manifest m;
	memset(&m, 0, sizeof(m));
	snprintf(m.version, sizeof(m.version), "0.1.3");
	snprintf(m.dol_url, sizeof(m.dol_url), "http://127.0.0.1:%u/badhash.dol",
			 (unsigned)srv.port);
	m.dol_size = sizeof(srv_dol);
	memset(m.dol_sha256, 'f', 64u);
	assert(update_apply_start_manifest(&m));
	assert(wait_apply_idle(5000u));
	assert(update_apply_status(NULL) == UPDATE_APPLY_ERR_HASH);
	assert(read_file_equals(p_dol, old_dol, sizeof(old_dol)));
	assert(!file_exists(p_tmp));

	snprintf(m.dol_url, sizeof(m.dol_url), "http://127.0.0.1:%u/junk.dol",
			 (unsigned)srv.port);
	m.dol_size = sizeof(html_junk);
	snprintf(m.dol_sha256, sizeof(m.dol_sha256), "%s", junk_sha_hex);
	assert(update_apply_start_manifest(&m));
	assert(wait_apply_idle(5000u));
	assert(update_apply_status(NULL) == UPDATE_APPLY_ERR_HASH);
	assert(read_file_equals(p_dol, old_dol, sizeof(old_dol)));
	assert(!file_exists(p_tmp));

	mock_server_stop(&srv);
	update_check_net_shutdown();
	clean_temp_dir(dir);
}

/* ---- Test 5: Mid-download cancel wakes quickly via 250 ms slices -------- */

static void test_mid_download_cancel_fast(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);

	char dir[128];
	make_temp_dir(dir, sizeof(dir), "cancel");
	char p_dol[256], p_tmp[256];
	snprintf(p_dol, sizeof(p_dol), "%s/boot.dol", dir);
	snprintf(p_tmp, sizeof(p_tmp), "%s/boot.dol.tmp", dir);

	uint8_t old_dol[512];
	uint8_t new_dol[2048];
	build_valid_dol(old_dol, sizeof(old_dol), 0x11u);
	build_valid_dol(new_dol, sizeof(new_dol), 0x44u);
	write_file_bytes(p_dol, old_dol, sizeof(old_dol));

	uint8_t sha[32];
	char sha_hex[65];
	assert(cw_sha256(new_dol, sizeof(new_dol), sha));
	cw_hex_encode(sha, 32u, sha_hex);

	struct mock_server srv;
	memset(&srv, 0, sizeof(srv));
	/* Send 512 bytes then stall for 5 s! */
	srv.routes[0] = (struct http_route) {"/stall.dol", new_dol, sizeof(new_dol),
										 0, 0, 512u, false};
	srv.route_count = 1;
	mock_server_start(&srv);

	update_check_net_shutdown();
	update_apply_set_pubkey_for_test(pk);
	update_apply_set_home_dir_for_test(dir);
	update_apply_set_stall_timeout_for_test(10000u);
	update_apply_set_fault_for_test(UPDATE_FAULT_NONE);

	struct update_manifest m;
	memset(&m, 0, sizeof(m));
	snprintf(m.version, sizeof(m.version), "0.1.3");
	snprintf(m.dol_url, sizeof(m.dol_url), "http://127.0.0.1:%u/stall.dol",
			 (unsigned)srv.port);
	m.dol_size = sizeof(new_dol);
	snprintf(m.dol_sha256, sizeof(m.dol_sha256), "%s", sha_hex);

	assert(update_apply_start_manifest(&m));

	/* Wait until server has accepted & worker entered DOWNLOADING. */
	ptime_t wait_dl = time_add_ms(time_get(), 3000u);
	while(!time_reached(time_get(), wait_dl)) {
		update_apply_poll();
		struct update_apply_progress p;
		if(update_apply_status(&p) == UPDATE_APPLY_DOWNLOADING
		   && p.bytes_done > 0)
			break;
		thread_msleep(10);
	}

	ptime_t t0 = time_get();
	update_apply_cancel();
	assert(wait_apply_idle(1500u));
	double cancel_ms = time_diff_s(t0, time_get()) * 1000.0;
	assert(cancel_ms < 1200.0); /* 250 ms slice: never blocks for 5 s/30 s! */
	assert(update_apply_status(NULL) == UPDATE_APPLY_CANCELLED);
	assert(read_file_equals(p_dol, old_dol, sizeof(old_dol)));
	assert(!file_exists(p_tmp));

	mock_server_stop(&srv);
	update_check_net_shutdown();
	clean_temp_dir(dir);
}

/* ---- Test 6: Slow-drip succeeds vs true stall fails --------------------- */

static void test_slow_drip_vs_stall_timeout(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);

	char dir[128];
	make_temp_dir(dir, sizeof(dir), "drip");
	char p_dol[256], p_tmp[256];
	snprintf(p_dol, sizeof(p_dol), "%s/boot.dol", dir);
	snprintf(p_tmp, sizeof(p_tmp), "%s/boot.dol.tmp", dir);

	uint8_t old_dol[512];
	uint8_t new_dol[1024];
	build_valid_dol(old_dol, sizeof(old_dol), 0x11u);
	build_valid_dol(new_dol, sizeof(new_dol), 0x55u);
	write_file_bytes(p_dol, old_dol, sizeof(old_dol));

	uint8_t sha[32];
	char sha_hex[65];
	assert(cw_sha256(new_dol, sizeof(new_dol), sha));
	cw_hex_encode(sha, 32u, sha_hex);

	struct mock_server srv;
	memset(&srv, 0, sizeof(srv));
	/* 6 chunks * 100 ms = ~500 ms total (> 350 ms stall cap), each gap < 350 ms */
	srv.routes[0] = (struct http_route) {"/drip.dol", new_dol, sizeof(new_dol),
										 6u, 100u, 0, false};
	/* True stall after 256 bytes -> must trip 350 ms inactivity timeout! */
	srv.routes[1] = (struct http_route) {"/hang.dol", new_dol, sizeof(new_dol),
										 0, 0, 256u, false};
	srv.route_count = 2;
	mock_server_start(&srv);

	update_check_net_shutdown();
	update_apply_set_pubkey_for_test(pk);
	update_apply_set_home_dir_for_test(dir);
	update_apply_set_stall_timeout_for_test(350u);
	update_apply_set_fault_for_test(UPDATE_FAULT_NONE);

	struct update_manifest m;
	memset(&m, 0, sizeof(m));
	snprintf(m.version, sizeof(m.version), "0.1.3");
	m.dol_size = sizeof(new_dol);
	snprintf(m.dol_sha256, sizeof(m.dol_sha256), "%s", sha_hex);

	/* 1. Slow-drip succeeds because inactivity timer resets on every chunk! */
	snprintf(m.dol_url, sizeof(m.dol_url), "http://127.0.0.1:%u/drip.dol",
			 (unsigned)srv.port);
	assert(update_apply_start_manifest(&m));
	assert(wait_apply_idle(5000u));
	assert(update_apply_status(NULL) == UPDATE_APPLY_DONE_RESTART);
	assert(read_file_equals(p_dol, new_dol, sizeof(new_dol)));

	/* 2. True stall fails cleanly without corrupting boot.dol! */
	write_file_bytes(p_dol, old_dol, sizeof(old_dol));
	snprintf(m.dol_url, sizeof(m.dol_url), "http://127.0.0.1:%u/hang.dol",
			 (unsigned)srv.port);
	assert(update_apply_start_manifest(&m));
	assert(wait_apply_idle(4000u));
	assert(update_apply_status(NULL) == UPDATE_APPLY_ERR_NET);
	assert(read_file_equals(p_dol, old_dol, sizeof(old_dol)));
	assert(!file_exists(p_tmp));

	mock_server_stop(&srv);
	update_check_net_shutdown();
	clean_temp_dir(dir);
}

/* ---- Test 7: Between-renames swap failure rolls back cleanly ------------ */

static void test_swap_rename_fault_rollback(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);

	char dir[128];
	make_temp_dir(dir, sizeof(dir), "rollback");
	char p_dol[256], p_bak[256], p_tmp[256], p_prev[256];
	snprintf(p_dol, sizeof(p_dol), "%s/boot.dol", dir);
	snprintf(p_bak, sizeof(p_bak), "%s/boot.dol.bak", dir);
	snprintf(p_tmp, sizeof(p_tmp), "%s/boot.dol.tmp", dir);
	snprintf(p_prev, sizeof(p_prev), "%s/boot.dol.prev", dir);

	uint8_t old_dol[512];
	uint8_t new_dol[1024];
	build_valid_dol(old_dol, sizeof(old_dol), 0x11u);
	build_valid_dol(new_dol, sizeof(new_dol), 0x66u);
	write_file_bytes(p_dol, old_dol, sizeof(old_dol));

	uint8_t sha[32];
	char sha_hex[65];
	assert(cw_sha256(new_dol, sizeof(new_dol), sha));
	cw_hex_encode(sha, 32u, sha_hex);

	struct mock_server srv;
	memset(&srv, 0, sizeof(srv));
	srv.routes[0] = (struct http_route) {"/boot.dol", new_dol, sizeof(new_dol),
										 0, 0, 0, false};
	srv.route_count = 1;
	mock_server_start(&srv);

	update_check_net_shutdown();
	update_apply_set_pubkey_for_test(pk);
	update_apply_set_home_dir_for_test(dir);
	update_apply_set_stall_timeout_for_test(0u);
	update_apply_set_fault_for_test(UPDATE_FAULT_SWAP_RENAME);

	struct update_manifest m;
	memset(&m, 0, sizeof(m));
	snprintf(m.version, sizeof(m.version), "0.1.3");
	snprintf(m.dol_url, sizeof(m.dol_url), "http://127.0.0.1:%u/boot.dol",
			 (unsigned)srv.port);
	m.dol_size = sizeof(new_dol);
	snprintf(m.dol_sha256, sizeof(m.dol_sha256), "%s", sha_hex);

	assert(update_apply_start_manifest(&m));
	assert(wait_apply_idle(5000u));
	assert(update_apply_status(NULL) == UPDATE_APPLY_ERR_IO);

	/* BOTH boot.dol (rolled back from .prev) AND boot.dol.bak MUST survive! */
	assert(read_file_equals(p_dol, old_dol, sizeof(old_dol)));
	assert(read_file_equals(p_bak, old_dol, sizeof(old_dol)));
	assert(!file_exists(p_tmp));
	assert(!file_exists(p_prev));

	update_apply_set_fault_for_test(UPDATE_FAULT_NONE);
	mock_server_stop(&srv);
	update_check_net_shutdown();
	clean_temp_dir(dir);
}

/* ---- Test 8: Boot cleanup removes stale temps & recovers .prev ---------- */

static void test_boot_cleanup_and_prev_recovery(void) {
	char dir[128];
	make_temp_dir(dir, sizeof(dir), "cleanup");
	char p_dol[256], p_tmp[256], p_bak_tmp[256], p_meta_tmp[256], p_prev[256];
	snprintf(p_dol, sizeof(p_dol), "%s/boot.dol", dir);
	snprintf(p_tmp, sizeof(p_tmp), "%s/boot.dol.tmp", dir);
	snprintf(p_bak_tmp, sizeof(p_bak_tmp), "%s/boot.dol.bak.tmp", dir);
	snprintf(p_meta_tmp, sizeof(p_meta_tmp), "%s/meta.xml.tmp", dir);
	snprintf(p_prev, sizeof(p_prev), "%s/boot.dol.prev", dir);

	static const char orig[] = "ORIG_DOL_BYTES";
	static const char junk[] = "PARTIAL_JUNK";

	/* Case A: boot.dol exists + stale .tmp files -> temps removed, boot.dol kept. */
	write_file_bytes(p_dol, orig, sizeof(orig) - 1u);
	write_file_bytes(p_tmp, junk, sizeof(junk) - 1u);
	write_file_bytes(p_bak_tmp, junk, sizeof(junk) - 1u);
	write_file_bytes(p_meta_tmp, junk, sizeof(junk) - 1u);
	write_file_bytes(p_prev, junk, sizeof(junk) - 1u);

	update_cleanup_stale_temps(dir);
	assert(read_file_equals(p_dol, orig, sizeof(orig) - 1u));
	assert(!file_exists(p_tmp));
	assert(!file_exists(p_bak_tmp));
	assert(!file_exists(p_meta_tmp));
	assert(!file_exists(p_prev));

	/* Case B: interrupted swap (boot.dol & meta.xml missing, .prev present) -> both recovered! */
	char p_meta[256], p_meta_prev[256];
	snprintf(p_meta, sizeof(p_meta), "%s/meta.xml", dir);
	snprintf(p_meta_prev, sizeof(p_meta_prev), "%s/meta.xml.prev", dir);
	(void)remove(p_dol);
	(void)remove(p_meta);
	write_file_bytes(p_prev, orig, sizeof(orig) - 1u);
	write_file_bytes(p_meta_prev, orig, sizeof(orig) - 1u);
	write_file_bytes(p_tmp, junk, sizeof(junk) - 1u);
	update_cleanup_stale_temps(dir);
	assert(read_file_equals(p_dol, orig, sizeof(orig) - 1u));
	assert(read_file_equals(p_meta, orig, sizeof(orig) - 1u));
	assert(!file_exists(p_prev));
	assert(!file_exists(p_meta_prev));
	assert(!file_exists(p_tmp));

	clean_temp_dir(dir);
}

int main(void) {
#ifdef _WIN32
	WSADATA wsa;
	assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
	time_reset();

	test_dol_header_validation();
	test_unprovisioned_key_fails_closed();
	test_e2e_signed_install_with_meta_xml();
	test_bad_hash_and_invalid_dol_rejected();
	test_mid_download_cancel_fast();
	test_slow_drip_vs_stall_timeout();
	test_swap_rename_fault_rollback();
	test_boot_cleanup_and_prev_recovery();

#ifdef _WIN32
	WSACleanup();
#endif
	printf("test_update_apply: PASS\n");
	return 0;
}
