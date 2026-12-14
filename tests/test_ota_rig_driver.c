/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	Non-tautological unit + loopback integration test for the committed
	CW_TEST_PROFILES-gated B2 OTA rig driver:
	  - --cw-ota-auto-apply and --cw-ota-test-key parse cleanly without
	    requiring --cw-tel-host (works for SD, physical USB, and .wad runs).
	  - Invalid lengths, non-hex, all-zero, and public zero-seed keys are
	    rejected fail-closed at parse time and in update_check_net_set_rig_pubkey.
	  - Live loopback HTTP verification: a manifest signed with a fresh
	    non-release Ed25519 keypair VERIFIES and publishes update_notice_available
	    when update_check_net_set_rig_pubkey(pk) is armed, and FAILS verification
	    after update_check_net_shutdown() clears the rig pubkey override!
*/

#include "config.h"
#include "game/hw_run.h"
#include "game/update_check.h"
#include "game/update_crypto.h"
#include "network/update_check_net.h"
#include "parson/parson.h"
#include "platform/thread.h"
#include "platform/time.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET test_sock_t;
#define TEST_INVALID_SOCK INVALID_SOCKET
#define test_close_sock closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int test_sock_t;
#define TEST_INVALID_SOCK (-1)
#define test_close_sock close
#endif

struct loopback_manifest_srv {
	test_sock_t listen_fd;
	uint16_t port;
	char resp[4096];
	size_t resp_len;
	int requests;
};

static void* loopback_srv_thread(void* arg) {
	struct loopback_manifest_srv* srv = arg;
	for(int i = 0; i < srv->requests; i++) {
		test_sock_t c = accept(srv->listen_fd, NULL, NULL);
		if(c == TEST_INVALID_SOCK)
			break;
		char req[512];
		(void)recv(c, req, sizeof(req), 0);
		size_t sent = 0;
		while(sent < srv->resp_len) {
			int n = send(c, srv->resp + sent, (int)(srv->resp_len - sent), 0);
			if(n <= 0)
				break;
			sent += (size_t)n;
		}
		test_close_sock(c);
	}
	return NULL;
}

static void start_loopback_manifest_srv(struct loopback_manifest_srv* srv,
										const char* body, size_t body_len,
										int requests, struct thread* out_thr) {
	memset(srv, 0, sizeof(*srv));
	srv->requests = requests;
	int hdr_len = snprintf(
		srv->resp, sizeof(srv->resp),
		"HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\n"
		"Connection: close\r\n\r\n",
		body_len);
	assert(hdr_len > 0 && (size_t)hdr_len + body_len < sizeof(srv->resp));
	memcpy(srv->resp + hdr_len, body, body_len);
	srv->resp_len = (size_t)hdr_len + body_len;

	srv->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	assert(srv->listen_fd != TEST_INVALID_SOCK);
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
	assert(thread_create(out_thr, loopback_srv_thread, srv, 1));
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
#ifdef _WIN32
	WSADATA wsa;
	assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif

	/* Deterministic synthetic test keypair (NOT the release key!). */
	uint8_t seed[CW_ED25519_SEED_SIZE];
	for(size_t i = 0; i < sizeof(seed); i++)
		seed[i] = (uint8_t)(0x41u + i);
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	cw_ed25519_public_from_seed(seed, pk);
	char pk_hex[65];
	static const char hexch[] = "0123456789abcdef";
	for(size_t i = 0; i < sizeof(pk); i++) {
		pk_hex[i * 2] = hexch[(pk[i] >> 4) & 0xFu];
		pk_hex[i * 2 + 1] = hexch[pk[i] & 0xFu];
	}
	pk_hex[64] = '\0';

	const char* zero_hex
		= "0000000000000000000000000000000000000000000000000000000000000000";
	const char* zero_seed_pk_hex
		= "3b6a27bcceb6a42d62a3a8d02a6f0d73653215771de243a63ac048a18b59da29";

	struct hw_run_config cfg;
	char err[128] = {0};

	/* 1. Valid flags parse cleanly without --cw-tel-host. */
	char* argv_ok[] = {(char*)"cavex", (char*)"--cw-ota-auto-apply",
					   (char*)"--cw-ota-test-key", pk_hex};
	assert(hw_run_parse_args(&cfg, 4, argv_ok, err, sizeof(err)));
	assert(!cfg.enabled);
	assert(cfg.ota_auto_apply);
	assert(cfg.ota_test_key_set);
	assert(memcmp(cfg.ota_test_key, pk, sizeof(pk)) == 0);

	/* 2. All-zero, zero-seed, short, and non-hex keys rejected fail-closed. */
	char* argv_zero[] = {(char*)"cavex", (char*)"--cw-ota-test-key",
						 (char*)zero_hex};
	assert(!hw_run_parse_args(&cfg, 3, argv_zero, err, sizeof(err)));
	assert(!cfg.ota_test_key_set);

	char* argv_zseed[] = {(char*)"cavex", (char*)"--cw-ota-test-key",
						  (char*)zero_seed_pk_hex};
	assert(!hw_run_parse_args(&cfg, 3, argv_zseed, err, sizeof(err)));

	char* argv_short[] = {(char*)"cavex", (char*)"--cw-ota-test-key",
						  (char*)"abcd"};
	assert(!hw_run_parse_args(&cfg, 3, argv_short, err, sizeof(err)));

	char* argv_nonhex[] = {(char*)"cavex", (char*)"--cw-ota-test-key",
						   (char*)"zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz"};
	assert(!hw_run_parse_args(&cfg, 3, argv_nonhex, err, sizeof(err)));

	uint8_t zeros[32] = {0};
	uint8_t zero_seed_pk[32] = {
		0x3b, 0x6a, 0x27, 0xbc, 0xce, 0xb6, 0xa4, 0x2d,
		0x62, 0xa3, 0xa8, 0xd0, 0x2a, 0x6f, 0x0d, 0x73,
		0x65, 0x32, 0x15, 0x77, 0x1d, 0xe2, 0x43, 0xa6,
		0x3a, 0xc0, 0x48, 0xa1, 0x8b, 0x59, 0xda, 0x29,
	};
	assert(!update_check_net_set_rig_pubkey(NULL));
	assert(!update_check_net_set_rig_pubkey(zeros));
	assert(!update_check_net_set_rig_pubkey(zero_seed_pk));

	/* 3. Non-tautological signature proof: sign a real CWUPD1 manifest with
	 * `seed` (different from the compiled-in release key) and serve it twice
	 * over loopback HTTP:
	 *   Pass A (rig pubkey armed): MUST verify and publish notice "0.9.9".
	 *   Pass B (after shutdown cleared rig pubkey): MUST FAIL verification
	 *           against the compiled-in release key (notice stays false). */
	const char* json_body
		= "{\"schema_version\":1,\"version\":\"0.9.9\",\"release_seq\":99,"
		  "\"min_asset_schema\":1,\"dol_url\":\"http://127.0.0.1:9/boot.dol\","
		  "\"dol_size\":1024,"
		  "\"dol_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
		  "\"changelog\":[\"Test rig OTA manifest\"]}";
	char env_buf[2048];
	size_t env_len = 0;
	assert(update_manifest_sign_envelope(
		seed, json_body, strlen(json_body), env_buf, sizeof(env_buf), &env_len));

	struct loopback_manifest_srv srv;
	struct thread srv_thr;
	start_loopback_manifest_srv(&srv, env_buf, env_len, 2, &srv_thr);

	char cfg_json[256];
	snprintf(cfg_json, sizeof(cfg_json),
			 "{\"update\":{\"check\":true,\"url\":\"http://127.0.0.1:%u/manifest.cwupd\"}}",
			 (unsigned)srv.port);
	struct config user_cfg = {0};
	user_cfg.root = json_parse_string(cfg_json);
	assert(user_cfg.root != NULL);

	/* Pass A: armed with rig pubkey -> verifies & publishes 0.9.9 */
	assert(update_check_net_set_rig_pubkey(pk));
	update_check_net_start(&user_cfg, "0.1.2");
	ptime_t deadline = time_add_ms(time_get(), 5000);
	while(!update_check_net_is_idle() && !time_reached(time_get(), deadline)) {
		update_check_net_poll();
		thread_msleep(5);
	}
	update_check_net_poll();
	assert(update_check_net_is_idle());
	char got_ver[32] = {0};
	assert(update_notice_available(got_ver, sizeof(got_ver))
		   && strcmp(got_ver, "0.9.9") == 0
		   && "manifest signed by rig key must verify when rig pubkey is armed");

	/* Shutdown MUST clear rig pubkey back to compiled-in release key. */
	assert(update_check_net_shutdown());
	assert(!update_notice_available(NULL, 0));

	/* Pass B: rig pubkey cleared -> exact same manifest MUST be rejected! */
	update_check_net_start(&user_cfg, "0.1.2");
	deadline = time_add_ms(time_get(), 5000);
	while(!update_check_net_is_idle() && !time_reached(time_get(), deadline)) {
		update_check_net_poll();
		thread_msleep(5);
	}
	update_check_net_poll();
	assert(update_check_net_is_idle());
	assert(!update_notice_available(NULL, 0)
		   && "after shutdown clears rig pubkey, test-key manifest must be rejected");
	assert(update_check_net_shutdown());

	thread_join(&srv_thr);
	test_close_sock(srv.listen_fd);
	json_value_free(user_cfg.root);
#ifdef _WIN32
	WSACleanup();
#endif

	puts("PASS test_ota_rig_driver: B2 CW_TEST_PROFILES flags + live Ed25519 rig pubkey verify/clear");
	return 0;
}
