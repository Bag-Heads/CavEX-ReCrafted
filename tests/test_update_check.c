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

/* Unit + loopback TCP integration tests for Milestone 2 #78
 * (opt-in "Update available" title notice). */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET test_sock_t;
#define TEST_SOCK_INVALID INVALID_SOCKET
#define test_sock_close(s) closesocket(s)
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
#endif

#include "config.h"
#include "game/update_check.h"
#include "network/update_check_net.h"
#include "platform/thread.h"
#include "platform/time.h"

/* ---- Pure unit tests: SemVer parsing & comparison ----------------------- */

static void test_version_parse_and_compare(void) {
	struct update_version v;

	assert(update_version_parse("0.1.2", &v));
	assert(v.major == 0 && v.minor == 1 && v.patch == 2 && !v.prerelease);

	assert(update_version_parse("v0.1.3", &v));
	assert(v.major == 0 && v.minor == 1 && v.patch == 3 && !v.prerelease);

	assert(update_version_parse("  \t V12.34.56 \r\n", &v));
	assert(v.major == 12 && v.minor == 34 && v.patch == 56 && !v.prerelease);

	assert(update_version_parse("0.1.3-rc.1", &v));
	assert(v.major == 0 && v.minor == 1 && v.patch == 3 && v.prerelease);

	assert(update_version_parse("v2.0.0-alpha-1+build.99", &v));
	assert(v.major == 2 && v.minor == 0 && v.patch == 0 && v.prerelease);

	assert(update_version_parse("1.0.0+20261204", &v));
	assert(v.major == 1 && v.minor == 0 && v.patch == 0 && !v.prerelease);

	/* Malformed / overflow inputs must be rejected. */
	assert(!update_version_parse(NULL, &v));
	assert(!update_version_parse("0.1.2", NULL));
	assert(!update_version_parse("", &v));
	assert(!update_version_parse("   ", &v));
	assert(!update_version_parse("v", &v));
	assert(!update_version_parse("1", &v));
	assert(!update_version_parse("1.2", &v));
	assert(!update_version_parse("1.2.3.4", &v));
	assert(!update_version_parse("1.2.3foo", &v));
	assert(!update_version_parse("1.2.3 bar", &v));
	assert(!update_version_parse("-1.0.0", &v));
	assert(!update_version_parse("1.-2.3", &v));
	assert(!update_version_parse("1.2.3-", &v));
	assert(!update_version_parse("1.2.3+", &v));
	assert(!update_version_parse("v1.2.a", &v));
	assert(!update_version_parse("99999999999999999999.0.0", &v));
	assert(!update_version_parse("0.99999999999999999999.0", &v));
	assert(!update_version_parse("0.0.99999999999999999999", &v));

	struct update_version a = {0, 1, 2, false};
	struct update_version b = {0, 1, 3, false};
	struct update_version c = {0, 2, 0, false};
	struct update_version d = {1, 0, 0, false};
	struct update_version pre = {0, 1, 3, true};

	assert(update_version_compare(a, a) == 0);
	assert(update_version_compare(a, b) < 0);
	assert(update_version_compare(b, a) > 0);
	assert(update_version_compare(b, c) < 0);
	assert(update_version_compare(c, d) < 0);
	/* SemVer 2.0.0: release > prerelease for identical major.minor.patch */
	assert(update_version_compare(pre, b) < 0);
	assert(update_version_compare(b, pre) > 0);
	assert(update_version_compare(pre, pre) == 0);

	assert(update_version_is_newer("0.1.2", "0.1.3"));
	assert(update_version_is_newer("0.1.2", "v0.1.3"));
	assert(update_version_is_newer("0.1.2-rc1", "0.1.2"));
	assert(!update_version_is_newer("0.1.2", "0.1.3-rc1"));
	assert(!update_version_is_newer("0.1.2", "0.1.2"));
	assert(!update_version_is_newer("0.1.2", "0.1.1"));
	assert(!update_version_is_newer("bad", "0.1.3"));
	assert(!update_version_is_newer("0.1.2", "bad"));
}

/* ---- Pure unit tests: URL parsing & CRLF injection guard ---------------- */

static void test_url_parse(void) {
	struct update_url u;
	char err[128];

	assert(update_url_parse("http://example.org", &u, err, sizeof(err)));
	assert(strcmp(u.host, "example.org") == 0);
	assert(u.port == 80);
	assert(strcmp(u.path, "/") == 0);

	assert(update_url_parse(
		"http://127.0.0.1:8080/api/v3/contents/cavex-recrafted", &u, err,
		sizeof(err)));
	assert(strcmp(u.host, "127.0.0.1") == 0);
	assert(u.port == 8080);
	assert(strcmp(u.path, "/api/v3/contents/cavex-recrafted") == 0);

	assert(update_url_parse("HTTP://mirror.local/ver?fmt=json#section", &u, err,
							sizeof(err)));
	assert(strcmp(u.host, "mirror.local") == 0);
	assert(u.port == 80);
	assert(strcmp(u.path, "/ver?fmt=json") == 0);

	assert(update_url_parse("http://mirror.local?a=1", &u, err, sizeof(err)));
	assert(strcmp(u.path, "/?a=1") == 0);

	/* Reject HTTPS with clear diagnostic. */
	assert(!update_url_parse("https://api.github.com/repos/x/y/releases/latest",
							 &u, err, sizeof(err)));
	assert(strcmp(err, "HTTPS not supported; use a plain-HTTP mirror URL") == 0);
	assert(!update_url_parse("HTTPS://example.org/ver", &u, err, sizeof(err)));
	assert(strcmp(err, "HTTPS not supported; use a plain-HTTP mirror URL") == 0);

	/* Reject non-HTTP, empty host, bad ports, CRLF/whitespace, oversized. */
	assert(!update_url_parse("ftp://example.org/ver", &u, err, sizeof(err)));
	assert(!update_url_parse("example.org/ver", &u, err, sizeof(err)));
	assert(!update_url_parse("http://", &u, err, sizeof(err)));
	assert(!update_url_parse("http:///path", &u, err, sizeof(err)));
	assert(!update_url_parse("http://:80/path", &u, err, sizeof(err)));
	assert(!update_url_parse("http://example.org:0/", &u, err, sizeof(err)));
	assert(!update_url_parse("http://example.org:65536/", &u, err, sizeof(err)));
	assert(!update_url_parse("http://example.org:abc/", &u, err, sizeof(err)));
	assert(!update_url_parse("http://example.org:/", &u, err, sizeof(err)));
	assert(!update_url_parse("http://example.org/a\r\nX-Inject: 1", &u, err,
							 sizeof(err)));
	assert(!update_url_parse("http://example.org/a b", &u, err, sizeof(err)));
	assert(!update_url_parse("http://ex\nample.org/", &u, err, sizeof(err)));

	char long_host[200];
	memcpy(long_host, "http://", 7);
	memset(long_host + 7, 'a', 140);
	long_host[147] = '\0';
	assert(!update_url_parse(long_host, &u, err, sizeof(err)));

	char long_path[320];
	memcpy(long_path, "http://a/", 9);
	memset(long_path + 9, 'b', 270);
	long_path[279] = '\0';
	assert(!update_url_parse(long_path, &u, err, sizeof(err)));
}

/* ---- Pure unit tests: HTTP request builder & response parser ------------ */

static void test_http_request_and_response(void) {
	struct update_url u;
	char req[512];

	assert(update_url_parse("http://example.org/api/latest", &u, NULL, 0));
	int n = update_http_build_request(&u, "0.1.2", req, sizeof(req));
	assert(n > 0);
	assert(strstr(req, "GET /api/latest HTTP/1.0\r\n") == req);
	assert(strstr(req, "Host: example.org\r\n") != NULL);
	assert(strstr(req, "User-Agent: CavEX/0.1.2\r\n") != NULL);
	assert(strstr(req, "Accept: application/json, text/plain\r\n") != NULL);
	assert(strstr(req, "Connection: close\r\n\r\n") != NULL);

	assert(update_url_parse("http://127.0.0.1:9090/v", &u, NULL, 0));
	n = update_http_build_request(&u, "0.1.2", req, sizeof(req));
	assert(n > 0);
	assert(strstr(req, "Host: 127.0.0.1:9090\r\n") != NULL);

	/* Undersized output buffer fails cleanly. */
	assert(update_http_build_request(&u, "0.1.2", req, 16) == -1);

	char ver[UPDATE_VERSION_STR_MAX];

	/* 1. GitHub Releases mirror JSON */
	const char* gh = "HTTP/1.1 200 OK\r\n"
					 "Content-Type: application/json\r\n\r\n"
					 "{\"tag_name\":\"v0.1.3\",\"name\":\"Release 0.1.3\"}";
	assert(update_http_parse_response(gh, strlen(gh), ver, sizeof(ver)));
	assert(strcmp(ver, "0.1.3") == 0);

	/* 2a. Open Shop Channel v3 JSON (top-level version) */
	const char* osc1 = "HTTP/1.0 200 OK\r\n\r\n{\"version\":\"0.2.0\"}";
	assert(update_http_parse_response(osc1, strlen(osc1), ver, sizeof(ver)));
	assert(strcmp(ver, "0.2.0") == 0);

	/* 2b. Open Shop Channel v3 JSON (nested meta.version) */
	const char* osc2
		= "HTTP/1.1 200 OK\r\n\r\n{\"meta\":{\"version\":\"v0.1.4\"}}";
	assert(update_http_parse_response(osc2, strlen(osc2), ver, sizeof(ver)));
	assert(strcmp(ver, "0.1.4") == 0);

	/* 3. Plain-text single-line version (CRLF and LF-only separator) */
	const char* txt1 = "HTTP/1.0 200 OK\r\n\r\n  v0.1.5 \r\n";
	assert(update_http_parse_response(txt1, strlen(txt1), ver, sizeof(ver)));
	assert(strcmp(ver, "0.1.5") == 0);

	const char* txt2 = "HTTP/1.0 200 OK\n\n0.1.6\n";
	assert(update_http_parse_response(txt2, strlen(txt2), ver, sizeof(ver)));
	assert(strcmp(ver, "0.1.6") == 0);

	/* 4. Chunked transfer-encoding across multiple chunks */
	const char* chunked = "HTTP/1.1 200 OK\r\n"
						  "Transfer-Encoding: chunked\r\n\r\n"
						  "c\r\n{\"version\": \r\n"
						  "9\r\n\"v0.1.7\"}\r\n"
						  "0\r\n\r\n";
	assert(update_http_parse_response(chunked, strlen(chunked), ver,
									  sizeof(ver)));
	assert(strcmp(ver, "0.1.7") == 0);

	/* Truncated chunked body (missing terminating 0 chunk) must fail. */
	const char* bad_chunk = "HTTP/1.1 200 OK\r\n"
							"Transfer-Encoding: chunked\r\n\r\n"
							"5\r\n0.1.7\r\n";
	assert(!update_http_parse_response(bad_chunk, strlen(bad_chunk), ver,
									   sizeof(ver)));

	/* Non-200 status rejection. */
	const char* r404 = "HTTP/1.1 404 Not Found\r\n\r\n0.1.9";
	const char* r500 = "HTTP/1.1 500 Internal Server Error\r\n\r\n0.1.9";
	const char* r301 = "HTTP/1.1 301 Moved\r\n\r\n0.1.9";
	const char* r2000 = "HTTP/1.1 2000 Weird\r\n\r\n0.1.9";
	assert(!update_http_parse_response(r404, strlen(r404), ver, sizeof(ver)));
	assert(!update_http_parse_response(r500, strlen(r500), ver, sizeof(ver)));
	assert(!update_http_parse_response(r301, strlen(r301), ver, sizeof(ver)));
	assert(!update_http_parse_response(r2000, strlen(r2000), ver, sizeof(ver)));

	/* Malformed JSON & non-SemVer body rejection. */
	const char* bad_json = "HTTP/1.0 200 OK\r\n\r\n{\"tag_name\": ";
	const char* missing_key = "HTTP/1.0 200 OK\r\n\r\n{\"other\":\"0.1.9\"}";
	const char* bad_ver = "HTTP/1.0 200 OK\r\n\r\n{\"tag_name\":\"nightly\"}";
	const char* html = "HTTP/1.0 200 OK\r\n\r\n<html><body>ok</body></html>";
	assert(
		!update_http_parse_response(bad_json, strlen(bad_json), ver, sizeof(ver)));
	assert(!update_http_parse_response(missing_key, strlen(missing_key), ver,
									   sizeof(ver)));
	assert(
		!update_http_parse_response(bad_ver, strlen(bad_ver), ver, sizeof(ver)));
	assert(!update_http_parse_response(html, strlen(html), ver, sizeof(ver)));

	/* Oversized payload (> UPDATE_HTTP_MAX_RESPONSE_BYTES) must be rejected. */
	size_t big_len = UPDATE_HTTP_MAX_RESPONSE_BYTES + 128u;
	char* big = (char*)malloc(big_len + 1u);
	assert(big != NULL);
	const char* hdr = "HTTP/1.0 200 OK\r\n\r\n";
	size_t hlen = strlen(hdr);
	memcpy(big, hdr, hlen);
	memset(big + hlen, ' ', big_len - hlen - 5u);
	memcpy(big + big_len - 5u, "0.1.9", 5u);
	big[big_len] = '\0';
	assert(!update_http_parse_response(big, big_len, ver, sizeof(ver)));
	free(big);

	/* Main-thread notice state */
	update_notice_clear();
	assert(!update_notice_available(ver, sizeof(ver)));
	update_notice_set_available("v0.1.3");
	assert(update_notice_available(ver, sizeof(ver)));
	assert(strcmp(ver, "0.1.3") == 0);
	update_notice_clear();
	assert(!update_notice_available(ver, sizeof(ver)));
}

/* ---- Loopback TCP server fixture for async worker integration tests ----- */

struct loopback_http_server {
	test_sock_t listen_sock;
	uint16_t port;
	const char* response;
	size_t response_len;
	struct thread thread;
	struct thread_mutex lock;
	bool stop;
	int accept_count;
	char last_request[1024];
};

static void* loopback_server_thread(void* arg) {
	struct loopback_http_server* s = (struct loopback_http_server*)arg;
	for(;;) {
		thread_mutex_lock(&s->lock);
		bool stopping = s->stop;
		thread_mutex_unlock(&s->lock);
		if(stopping)
			break;

		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(s->listen_sock, &rfds);
		struct timeval tv;
		tv.tv_sec = 0;
		tv.tv_usec = 20000; /* 20 ms */
#ifdef _WIN32
		int sel = select(0, &rfds, NULL, NULL, &tv);
#else
		int sel = select(s->listen_sock + 1, &rfds, NULL, NULL, &tv);
#endif
		if(sel <= 0)
			continue;

		test_sock_t client = accept(s->listen_sock, NULL, NULL);
		if(client == TEST_SOCK_INVALID)
			continue;

#ifdef _WIN32
		DWORD rto = 2000;
		(void)setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (const char*)&rto,
						 sizeof(rto));
#else
		struct timeval rto = {.tv_sec = 2, .tv_usec = 0};
		(void)setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &rto, sizeof(rto));
#endif

		char req_buf[1024];
		size_t req_got = 0;
		while(req_got + 1 < sizeof(req_buf)) {
#ifdef _WIN32
			int r = recv(client, req_buf + req_got,
						 (int)(sizeof(req_buf) - 1 - req_got), 0);
#else
			int r = (int)recv(client, req_buf + req_got,
							  sizeof(req_buf) - 1 - req_got, 0);
#endif
			if(r <= 0)
				break;
			req_got += (size_t)r;
			req_buf[req_got] = '\0';
			if(strstr(req_buf, "\r\n\r\n") != NULL)
				break;
		}
		req_buf[req_got] = '\0';

		size_t sent = 0;
		while(sent < s->response_len) {
#ifdef _WIN32
			int w = send(client, s->response + sent,
						 (int)(s->response_len - sent), 0);
#else
			int w = (int)send(client, s->response + sent,
							  s->response_len - sent, 0);
#endif
			if(w <= 0)
				break;
			sent += (size_t)w;
		}

		test_sock_close(client);

		thread_mutex_lock(&s->lock);
		s->accept_count++;
		snprintf(s->last_request, sizeof(s->last_request), "%s", req_buf);
		thread_mutex_unlock(&s->lock);
		break;
	}
	return NULL;
}

static bool loopback_server_start(struct loopback_http_server* s,
								  const char* response) {
	memset(s, 0, sizeof(*s));
	s->listen_sock = TEST_SOCK_INVALID;
	s->response = response;
	s->response_len = strlen(response);

	test_sock_t ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if(ls == TEST_SOCK_INVALID)
		return false;

	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = 0; /* ephemeral port */

	if(bind(ls, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
		test_sock_close(ls);
		return false;
	}
	if(listen(ls, 4) != 0) {
		test_sock_close(ls);
		return false;
	}

	socklen_t alen = sizeof(addr);
	if(getsockname(ls, (struct sockaddr*)&addr, &alen) != 0) {
		test_sock_close(ls);
		return false;
	}

	s->listen_sock = ls;
	s->port = ntohs(addr.sin_port);
	if(!thread_mutex_init(&s->lock)) {
		test_sock_close(ls);
		s->listen_sock = TEST_SOCK_INVALID;
		return false;
	}
	if(!thread_create(&s->thread, loopback_server_thread, s, 32)) {
		thread_mutex_destroy(&s->lock);
		test_sock_close(ls);
		s->listen_sock = TEST_SOCK_INVALID;
		return false;
	}
	return true;
}

static void loopback_server_stop(struct loopback_http_server* s) {
	thread_mutex_lock(&s->lock);
	s->stop = true;
	thread_mutex_unlock(&s->lock);
	thread_join(&s->thread);
	if(s->listen_sock != TEST_SOCK_INVALID) {
		test_sock_close(s->listen_sock);
		s->listen_sock = TEST_SOCK_INVALID;
	}
	thread_mutex_destroy(&s->lock);
}

/* Allocate a loopback port and close it immediately so connects refuse. */
static uint16_t allocate_closed_loopback_port(void) {
	test_sock_t ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	assert(ls != TEST_SOCK_INVALID);
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = 0;
	assert(bind(ls, (struct sockaddr*)&addr, sizeof(addr)) == 0);
	socklen_t alen = sizeof(addr);
	assert(getsockname(ls, (struct sockaddr*)&addr, &alen) == 0);
	uint16_t port = ntohs(addr.sin_port);
	test_sock_close(ls);
	return port;
}

static void make_config_from_json(struct config* cfg, const char* json_str) {
	memset(cfg, 0, sizeof(*cfg));
	cfg->root = json_parse_string(json_str);
	assert(cfg->root != NULL);
}

static bool wait_for_update_idle(unsigned int timeout_ms) {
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

static void test_net_opt_in_off(void) {
	struct loopback_http_server srv;
	assert(loopback_server_start(
		&srv, "HTTP/1.0 200 OK\r\n\r\n{\"tag_name\":\"v9.9.9\"}"));

	char json[256];
	snprintf(json, sizeof(json),
			 "{\"update\":{\"check\":false,\"url\":\"http://127.0.0.1:%u/"
			 "latest\"}}",
			 (unsigned)srv.port);

	struct config cfg;
	make_config_from_json(&cfg, json);

	update_check_net_shutdown();
	update_check_net_start(&cfg, "0.1.2");
	/* Must be immediately idle with zero thread/socket/connection activity. */
	assert(update_check_net_is_idle());
	update_check_net_poll();
	thread_msleep(40);
	assert(!update_notice_available(NULL, 0));

	loopback_server_stop(&srv);
	assert(srv.accept_count == 0);
	update_check_net_shutdown();
	config_destroy(&cfg);

	/* Also verify absent "update" section defaults to OFF. */
	make_config_from_json(&cfg, "{}");
	update_check_net_start(&cfg, "0.1.2");
	assert(update_check_net_is_idle());
	assert(!update_notice_available(NULL, 0));
	update_check_net_shutdown();
	config_destroy(&cfg);
}

static void test_net_newer_github_json(void) {
	static const char resp[]
		= "HTTP/1.1 200 OK\r\n"
		  "Content-Type: application/json\r\n\r\n"
		  "{\"tag_name\":\"v0.1.3\"}";

	/* 1. With the provisioned release pubkey active, an unsigned legacy JSON
	 *    response MUST be rejected (no silent downgrade to unsigned notices). */
	{
		struct loopback_http_server srv;
		assert(loopback_server_start(&srv, resp));
		char json[256];
		snprintf(json, sizeof(json),
				 "{\"update\":{\"check\":true,\"url\":\"http://127.0.0.1:%u/"
				 "releases/latest\"}}",
				 (unsigned)srv.port);
		struct config cfg;
		make_config_from_json(&cfg, json);

		update_check_net_shutdown();
		update_apply_set_pubkey_for_test(NULL);
		update_check_net_start(&cfg, "0.1.2");
		assert(wait_for_update_idle(5000));
		assert(!update_notice_available(NULL, 0));

		loopback_server_stop(&srv);
		assert(srv.accept_count == 1);
		update_check_net_shutdown();
		config_destroy(&cfg);
	}

	/* 2. With an explicitly unprovisioned all-zero key (legacy M2 mode),
	 *    the plain GitHub JSON fallback still parses and exposes "0.1.3". */
	struct loopback_http_server srv;
	assert(loopback_server_start(&srv, resp));

	char json[256];
	snprintf(json, sizeof(json),
			 "{\"update\":{\"check\":true,\"url\":\"http://127.0.0.1:%u/"
			 "releases/latest\"}}",
			 (unsigned)srv.port);

	struct config cfg;
	make_config_from_json(&cfg, json);

	uint8_t zero_pk[32];
	memset(zero_pk, 0, sizeof(zero_pk));
	update_check_net_shutdown();
	update_apply_set_pubkey_for_test(zero_pk);
	update_check_net_start(&cfg, "0.1.2");
	assert(wait_for_update_idle(5000));

	char ver[UPDATE_VERSION_STR_MAX];
	assert(update_notice_available(ver, sizeof(ver)));
	assert(strcmp(ver, "0.1.3") == 0);

	loopback_server_stop(&srv);
	assert(srv.accept_count == 1);
	assert(strstr(srv.last_request, "GET /releases/latest HTTP/1.0\r\n")
		   == srv.last_request);
	assert(strstr(srv.last_request, "User-Agent: CavEX/0.1.2\r\n") != NULL);

	update_apply_set_pubkey_for_test(NULL);
	update_check_net_shutdown();
	assert(!update_notice_available(NULL, 0));
	config_destroy(&cfg);
}

static void test_net_same_older_and_prerelease(void) {
	const char* cases[3] = {
		"HTTP/1.0 200 OK\r\n\r\n{\"version\":\"0.1.2\"}",
		"HTTP/1.0 200 OK\r\n\r\n0.1.1\n",
		"HTTP/1.0 200 OK\r\n\r\n{\"tag_name\":\"v0.1.3-rc1\"}",
	};
	/* Exercise legacy unsigned version-comparison branches with unprovisioned key
	 * so these cases cannot vacuously pass via signature rejection. */
	uint8_t zero_pk[32];
	memset(zero_pk, 0, sizeof(zero_pk));
	for(size_t i = 0; i < 3; i++) {
		struct loopback_http_server srv;
		assert(loopback_server_start(&srv, cases[i]));

		char json[256];
		snprintf(json, sizeof(json),
				 "{\"update\":{\"check\":true,\"url\":\"http://127.0.0.1:%u/"
				 "check\"}}",
				 (unsigned)srv.port);

		struct config cfg;
		make_config_from_json(&cfg, json);

		update_check_net_shutdown();
		update_apply_set_pubkey_for_test(zero_pk);
		update_check_net_start(&cfg, "0.1.2");
		assert(wait_for_update_idle(5000));
		assert(!update_notice_available(NULL, 0));

		loopback_server_stop(&srv);
		assert(srv.accept_count == 1);

		update_apply_set_pubkey_for_test(NULL);
		update_check_net_shutdown();
		config_destroy(&cfg);
	}
}

static void test_net_http_500_and_conn_refused(void) {
	/* 1. HTTP 500 error fails silently and reaps cleanly. */
	struct loopback_http_server srv;
	assert(loopback_server_start(
		&srv, "HTTP/1.1 500 Internal Server Error\r\n\r\n{\"version\":\"9.9.9\"}"));

	char json[256];
	snprintf(json, sizeof(json),
			 "{\"update\":{\"check\":true,\"url\":\"http://127.0.0.1:%u/"
			 "err\"}}",
			 (unsigned)srv.port);

	struct config cfg;
	make_config_from_json(&cfg, json);

	update_check_net_shutdown();
	update_check_net_start(&cfg, "0.1.2");
	assert(wait_for_update_idle(5000));
	assert(!update_notice_available(NULL, 0));

	loopback_server_stop(&srv);
	assert(srv.accept_count == 1);
	update_check_net_shutdown();
	config_destroy(&cfg);

	/* 2. Closed port (connection refused) fails silently and reaps cleanly. */
	uint16_t closed_port = allocate_closed_loopback_port();
	snprintf(json, sizeof(json),
			 "{\"update\":{\"check\":true,\"url\":\"http://127.0.0.1:%u/"
			 "closed\"}}",
			 (unsigned)closed_port);
	make_config_from_json(&cfg, json);

	update_check_net_shutdown();
	update_check_net_start(&cfg, "0.1.2");
	assert(wait_for_update_idle(8000));
	assert(!update_notice_available(NULL, 0));

	update_check_net_shutdown();
	config_destroy(&cfg);
}

static void test_net_https_rejected_synchronously(void) {
	struct config cfg;
	make_config_from_json(
		&cfg,
		"{\"update\":{\"check\":true,\"url\":"
		"\"https://api.github.com/repos/x/y/releases/latest\"}}");

	update_check_net_shutdown();
	update_check_net_start(&cfg, "0.1.2");
	/* Rejected synchronously without spawning any worker thread. */
	assert(update_check_net_is_idle());
	assert(!update_notice_available(NULL, 0));

	update_check_net_shutdown();
	config_destroy(&cfg);
}

int main(void) {
#ifdef _WIN32
	WSADATA wsa;
	assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
	time_reset();

	test_version_parse_and_compare();
	test_url_parse();
	test_http_request_and_response();

	test_net_opt_in_off();
	test_net_newer_github_json();
	test_net_same_older_and_prerelease();
	test_net_http_500_and_conn_refused();
	test_net_https_rejected_synchronously();

#ifdef _WIN32
	WSACleanup();
#endif
	puts("test_update_check: ALL PASS");
	return 0;
}
