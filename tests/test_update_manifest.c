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

/* Unit & adversarial security tests for Wii-safe signed GitHub autoupdater
 * manifest verification and 4-part SemVer (U2):
 *  - 3-or-4-part SemVer matrix (0.1.2 == 0.1.2.0 < 0.1.2.1 < 0.1.2.10 < 0.1.3)
 *  - Verify-before-parse: 3,000-deep hostile JSON rejected at signature check
 *    before JSON parsing; validly signed depth-16 vs depth-17, mismatched
 *    brackets {[}], trailing garbage & second root JSON object, UTF-8 BOM
 *  - \u0000 Unicode NUL escape rejected across ALL string fields
 *  - >16 KiB cap, exact 16,384 B max boundary, short/empty payloads, CRLF hdr
 *  - Anti-replay (release_seq <= current_seq), 2^53-1 boundary, anti-downgrade
 *  - ASCII-only changelog sanitization (blocks 0xA7 Beta colour & non-ASCII)
 *  - URL non-ASCII rejection & half-present/null meta_xml_* validation
 *  - HTTP error classification (404, empty, >20 KiB, >16 KiB body in <=20 KiB)
 *  - Unprovisioned all-zero pubkey, min_asset_schema & manual_update_required */

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/update_check.h"
#include "game/update_crypto.h"

static void make_test_keypair(uint8_t seed[CW_ED25519_SEED_SIZE],
							  uint8_t pk[CW_ED25519_PUBKEY_SIZE]) {
	assert(cw_hex_decode(
		"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
		seed, CW_ED25519_SEED_SIZE));
	assert(cw_ed25519_public_from_seed(seed, pk));
}

static bool dummy_start_hook(void) {
	return true;
}

static void dummy_cancel_hook(void) {
}

static bool s_avail_flag;
static bool dummy_avail_hook(void) {
	return s_avail_flag;
}

static void test_four_part_semver_matrix(void) {
	struct update_semver v;

	assert(update_semver_parse("0.1.2", &v));
	assert(v.major == 0 && v.minor == 1 && v.patch == 2 && v.hotfix == 0
		   && !v.prerelease);

	assert(update_semver_parse("0.1.2.1", &v));
	assert(v.major == 0 && v.minor == 1 && v.patch == 2 && v.hotfix == 1
		   && !v.prerelease);

	assert(update_semver_parse("  v0.1.2.10+wii  ", &v));
	assert(v.major == 0 && v.minor == 1 && v.patch == 2 && v.hotfix == 10
		   && !v.prerelease);

	assert(update_semver_parse("V0.1.2.1-rc.1", &v));
	assert(v.major == 0 && v.minor == 1 && v.patch == 2 && v.hotfix == 1
		   && v.prerelease);

	/* Strict ordering: 0.1.2 == 0.1.2.0 < 0.1.2.1 < 0.1.2.10 < 0.1.3 */
	struct update_semver v012, v0120, v0121, v01210, v013, v0121pre;
	assert(update_semver_parse("0.1.2", &v012));
	assert(update_semver_parse("0.1.2.0", &v0120));
	assert(update_semver_parse("0.1.2.1", &v0121));
	assert(update_semver_parse("0.1.2.10", &v01210));
	assert(update_semver_parse("0.1.3", &v013));
	assert(update_semver_parse("0.1.2.1-rc1", &v0121pre));

	assert(update_semver_compare(v012, v0120) == 0);
	assert(update_semver_compare(v012, v0121) < 0);
	assert(update_semver_compare(v0121, v01210) < 0);
	assert(update_semver_compare(v01210, v013) < 0);
	assert(update_semver_compare(v0121pre, v0121) < 0);

	assert(update_semver_is_newer("0.1.2", "0.1.2.1"));
	assert(update_semver_is_newer("0.1.2.1", "0.1.2.2"));
	assert(update_semver_is_newer("0.1.2.1", "0.1.2.10"));
	assert(update_semver_is_newer("0.1.2.10", "0.1.3"));
	assert(update_semver_is_newer("0.1.2.1-rc1", "0.1.2.1"));
	assert(!update_semver_is_newer("0.1.2", "0.1.2.0"));
	assert(!update_semver_is_newer("0.1.2.1", "0.1.2"));
	assert(!update_semver_is_newer("0.1.2", "0.1.2.1-rc1"));

	/* Reject malformed, leading zeros, 5-part, overflow, garbage. */
	assert(!update_semver_parse(NULL, &v));
	assert(!update_semver_parse("0.1.2", NULL));
	assert(!update_semver_parse("", &v));
	assert(!update_semver_parse("1.2", &v));
	assert(!update_semver_parse("1.2.3.", &v));
	assert(!update_semver_parse("1.2.3.4.5", &v));
	assert(!update_semver_parse("01.2.3", &v));
	assert(!update_semver_parse("0.1.2.01", &v));
	assert(!update_semver_parse("4294967296.0.0", &v));
	assert(!update_semver_parse("0.0.0.4294967296", &v));
	assert(!update_semver_parse("0.1.2.1foo", &v));
	assert(!update_semver_parse("0.1.2.1-", &v));
	assert(!update_semver_parse("0.1.2.1+", &v));
}

static void test_json_depth_and_structure_guards(void) {
	/* Brackets inside string literals with escaped quotes/backslashes do not count. */
	static const char tricky_str[] = "{\"s\":\"[[[[[[[[[[[[[[[[\\\"\\\\\\\"\"}";
	assert(update_json_depth_within(tricky_str, sizeof(tricky_str) - 1u, 1u));

	/* Mismatched brackets rejected. */
	assert(!update_json_depth_within("{[}]", 4u, 16u));
	assert(!update_json_depth_within("[}", 2u, 16u));
	assert(!update_json_depth_within("{\"a\":1}}", 8u, 16u));
	assert(!update_json_depth_within("{\"a\":\"unterminated}", 19u, 16u));

	/* Exact depth 16 passes; depth 17 fails; UINT32_MAX does not overflow. */
	char d16[33];
	memset(d16, '[', 16u);
	memset(d16 + 16u, ']', 16u);
	d16[32] = '\0';
	assert(update_json_depth_within(d16, 32u, 16u));
	assert(!update_json_depth_within(d16, 32u, 15u));
	assert(update_json_depth_within(d16, 32u, UINT32_MAX));
	assert(!update_json_depth_within(d16, 32u, 0u));
}

static void test_signed_manifest_happy_paths(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);

	static const char json[] =
		"{"
		"\"schema_version\":1,"
		"\"release_seq\":42,"
		"\"version\":\"v0.1.2.1\","
		"\"changelog\":["
		"  \"- Fixed split-screen portal freeze\","
		"  \"* Fixed Wii shutdown\","
		"  \"\\u0001   Trimmed after ctrl\","
		"  \"Safe \\u00a74no-color\\u00c2\\u00a72text\","
		"  \"\\u0001\\t\\u0002\","
		"  \"Line 5\","
		"  \"Line 6\","
		"  \"Line 7 truncated by cap\""
		"],"
		"\"dol_url\":\"http://updates.example.org/cavex/0.1.2.1/boot.dol\","
		"\"dol_size\":4512340,"
		"\"dol_sha256\":\"0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef\","
		"\"meta_xml_url\":\"http://updates.example.org/cavex/0.1.2.1/meta.xml\","
		"\"meta_xml_sha256\":\"fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210\","
		"\"min_asset_schema\":1,"
		"\"manual_update_required\":false"
		"}";

	char env[2048];
	size_t env_len = 0;
	assert(update_manifest_sign_envelope(seed, json, sizeof(json) - 1u, env,
										 sizeof(env), &env_len));

	struct update_manifest m;
	enum update_manifest_err err = update_manifest_verify_and_parse(
		env, env_len, pk, "0.1.2", 41u, 1u, &m);
	assert(err == UPDATE_MANIFEST_OK);
	assert(m.schema_version == 1u);
	assert(m.release_seq == 42u);
	assert(strcmp(m.version, "0.1.2.1") == 0);
	assert(m.changelog_count == UPDATE_MAX_SUMMARY_LINES);
	assert(strcmp(m.changelog[0], "Fixed split-screen portal freeze") == 0);
	assert(strcmp(m.changelog[1], "Fixed Wii shutdown") == 0);
	assert(strcmp(m.changelog[2], "Trimmed after ctrl") == 0);
	/* Beta colour 0xA7 / non-ASCII stripped to pure ASCII. */
	assert(strcmp(m.changelog[3], "Safe 4no-color2text") == 0);
	/* Control+space-only entry was skipped cleanly without leaving dirty bytes. */
	assert(strcmp(m.changelog[4], "Line 5") == 0);
	assert(strcmp(m.changelog[5], "Line 6") == 0);
	assert(strcmp(m.dol_url, "http://updates.example.org/cavex/0.1.2.1/boot.dol")
		   == 0);
	assert(m.dol_size == 4512340u);
	assert(strcmp(m.dol_sha256,
				  "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef")
		   == 0);
	assert(m.has_meta_xml);
	assert(strcmp(m.meta_xml_url,
				  "http://updates.example.org/cavex/0.1.2.1/meta.xml")
		   == 0);
	assert(m.min_asset_schema == 1u);
	assert(!m.manual_update_required);
	assert(!m.manual_only);

	/* Both-null meta_xml_* and boundary values: dol_size=256 & 16MiB,
	 * release_seq=2^53-1. */
	static const char boundary_json[] =
		"{"
		"\"schema_version\":1,\"release_seq\":9007199254740991,"
		"\"version\":\"0.1.2.1\",\"changelog\":[],"
		"\"dol_url\":\"http://example.org/boot.dol\",\"dol_size\":256,"
		"\"dol_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
		"\"meta_xml_url\":null,\"meta_xml_sha256\":null"
		"}";
	assert(update_manifest_sign_envelope(seed, boundary_json,
										 sizeof(boundary_json) - 1u, env,
										 sizeof(env), &env_len));
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 1u, 1u,
											&m)
		   == UPDATE_MANIFEST_OK);
	assert(m.release_seq == UINT64_C(9007199254740991));
	assert(m.dol_size == 256u);
	assert(!m.has_meta_xml);

	/* Exact 16,384 B max signed manifest boundary must succeed. */
	size_t max_json_len = UPDATE_MANIFEST_MAX_BYTES - UPDATE_MANIFEST_HEADER_LEN;
	char* max_json = (char*)malloc(max_json_len + 1u);
	char* max_env = (char*)malloc(UPDATE_MANIFEST_MAX_BYTES + 1u);
	assert(max_json && max_env);
	size_t blen = sizeof(boundary_json) - 1u;
	memcpy(max_json, boundary_json, blen);
	memset(max_json + blen, ' ', max_json_len - blen);
	max_json[max_json_len] = '\0';
	assert(update_manifest_sign_envelope(seed, max_json, max_json_len, max_env,
										 UPDATE_MANIFEST_MAX_BYTES + 1u,
										 &env_len));
	assert(env_len == UPDATE_MANIFEST_MAX_BYTES);
	assert(update_manifest_verify_and_parse(max_env, env_len, pk, "0.1.2", 1u,
											1u, &m)
		   == UPDATE_MANIFEST_OK);
	free(max_json);
	free(max_env);

	/* HTTP/1.1 200 chunked transport happy path. */
	assert(update_manifest_sign_envelope(seed, json, sizeof(json) - 1u, env,
										 sizeof(env), &env_len));
	char http_buf[4096];
	int hn = snprintf(http_buf, sizeof(http_buf),
					  "HTTP/1.1 200 OK\r\n"
					  "Transfer-Encoding: chunked\r\n\r\n"
					  "%x\r\n%.*s\r\n0\r\n\r\n",
					  (unsigned)env_len, (int)env_len, env);
	assert(hn > 0 && (size_t)hn < sizeof(http_buf));
	struct update_manifest m_http;
	assert(update_http_parse_signed_manifest(http_buf, (size_t)hn, pk, "0.1.2",
											 41u, 1u, &m_http)
		   == UPDATE_MANIFEST_OK);
	assert(m_http.release_seq == 42u);
	assert(strcmp(m_http.version, "0.1.2.1") == 0);
}

static void test_verify_before_parse_and_hostile_json(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);

	/* 1. Hostile 3,000-deep nested JSON with forged signature MUST fail at
	 *    signature verification BEFORE touching JSON (safe on 64 KB stack). */
	const size_t nest = 3000u;
	size_t bad_len = UPDATE_MANIFEST_HEADER_LEN + 2u * nest;
	char* hostile = (char*)malloc(bad_len + 1u);
	assert(hostile != NULL);
	memcpy(hostile, "CWUPD1 ", 7u);
	memset(hostile + 7u, '0', UPDATE_SIG_HEX_LEN);
	hostile[UPDATE_MANIFEST_HEADER_LEN - 1u] = '\n';
	memset(hostile + UPDATE_MANIFEST_HEADER_LEN, '[', nest);
	memset(hostile + UPDATE_MANIFEST_HEADER_LEN + nest, ']', nest);
	hostile[bad_len] = '\0';

	struct update_manifest m;
	assert(update_manifest_verify_and_parse(hostile, bad_len, pk, "0.1.2", 1u,
											1u, &m)
		   == UPDATE_MANIFEST_ERR_SIGNATURE);
	free(hostile);

	/* 2. Even a VALIDLY SIGNED 17-deep JSON payload must be rejected by the
	 *    non-recursive depth-16 guard before parson runs. */
	char deep_json[256];
	size_t dpos = 0;
	for(int i = 0; i < 17; i++) {
		deep_json[dpos++] = '{';
		deep_json[dpos++] = '"';
		deep_json[dpos++] = 'a';
		deep_json[dpos++] = '"';
		deep_json[dpos++] = ':';
	}
	deep_json[dpos++] = '1';
	for(int i = 0; i < 17; i++)
		deep_json[dpos++] = '}';
	deep_json[dpos] = '\0';

	char env[2048];
	size_t env_len = 0;
	assert(update_manifest_sign_envelope(seed, deep_json, dpos, env,
										 sizeof(env), &env_len));
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 1u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_JSON_DEPTH);

	/* 3. Legacy update_http_parse_response also rejects deeply nested JSON
	 *    and \u0000-embedded version strings cleanly. */
	char deep_http[2048];
	const char* hdr = "HTTP/1.0 200 OK\r\n\r\n";
	size_t hlen = strlen(hdr);
	memcpy(deep_http, hdr, hlen);
	for(size_t i = 0; i < 500u; i++)
		deep_http[hlen + i] = '{';
	for(size_t i = 0; i < 500u; i++)
		deep_http[hlen + 500u + i] = '}';
	char legacy_ver[UPDATE_VERSION_STR_MAX];
	assert(!update_http_parse_response(deep_http, hlen + 1000u, legacy_ver,
									   sizeof(legacy_ver)));
	static const char legacy_u0[]
		= "HTTP/1.0 200 OK\r\n\r\n{\"tag_name\":\"v0.1.3\\u0000-rc.1\"}";
	assert(!update_http_parse_response(legacy_u0, sizeof(legacy_u0) - 1u,
									   legacy_ver, sizeof(legacy_ver)));

	/* 4. Short/empty payloads return ERR_ENVELOPE (NOT ERR_TOO_LARGE);
	 *    oversized > 16 KiB returns ERR_TOO_LARGE. */
	assert(update_manifest_verify_and_parse("", 0u, pk, "0.1.2", 1u, 1u, &m)
		   == UPDATE_MANIFEST_ERR_ENVELOPE);
	assert(update_manifest_verify_and_parse(env, 135u, pk, "0.1.2", 1u, 1u, &m)
		   == UPDATE_MANIFEST_ERR_ENVELOPE);
	assert(update_manifest_verify_and_parse(env, 136u, pk, "0.1.2", 1u, 1u, &m)
		   == UPDATE_MANIFEST_ERR_ENVELOPE);
	assert(update_manifest_verify_and_parse(env, 137u, pk, "0.1.2", 1u, 1u, &m)
		   == UPDATE_MANIFEST_ERR_ENVELOPE);

	size_t huge_len = UPDATE_MANIFEST_MAX_BYTES + 1u;
	char* huge = (char*)malloc(huge_len);
	assert(huge != NULL);
	memset(huge, 'A', huge_len);
	assert(update_manifest_verify_and_parse(huge, huge_len, pk, "0.1.2", 1u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_TOO_LARGE);
	free(huge);

	/* 5. All-zero unprovisioned pubkey rejected before envelope/JSON. */
	uint8_t zero_pk[CW_ED25519_PUBKEY_SIZE];
	memset(zero_pk, 0, sizeof(zero_pk));
	assert(update_manifest_verify_and_parse(env, env_len, zero_pk, "0.1.2", 1u,
											1u, &m)
		   == UPDATE_MANIFEST_ERR_KEY_UNPROVISIONED);

	/* 6. Tampering 1 byte of the changelog invalidates the signature! */
	static const char good_json[] =
		"{"
		"\"schema_version\":1,\"release_seq\":10,\"version\":\"0.1.3\","
		"\"changelog\":[\"Safe bugfix\"],"
		"\"dol_url\":\"http://example.org/boot.dol\",\"dol_size\":4096,"
		"\"dol_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\""
		"}";
	assert(update_manifest_sign_envelope(seed, good_json,
										 sizeof(good_json) - 1u, env,
										 sizeof(env), &env_len));
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 9u, 1u,
											&m)
		   == UPDATE_MANIFEST_OK);

	char* cl_ptr = strstr(env, "Safe bugfix");
	assert(cl_ptr != NULL);
	cl_ptr[0] = 'F';
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 9u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_SIGNATURE);
	assert(m.version[0] == '\0' && m.release_seq == 0 && m.changelog_count == 0);

	/* 7. Validly signed payload with trailing garbage, 2nd root object, UTF-8
	 *    BOM, or raw embedded NUL rejected at schema check! */
	char trailing[512];
	snprintf(trailing, sizeof(trailing), "%sGARBAGE", good_json);
	assert(update_manifest_sign_envelope(seed, trailing, strlen(trailing), env,
										 sizeof(env), &env_len));
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 9u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_JSON_SCHEMA);

	snprintf(trailing, sizeof(trailing), "%s{\"version\":\"9.9.9\"}", good_json);
	assert(update_manifest_sign_envelope(seed, trailing, strlen(trailing), env,
										 sizeof(env), &env_len));
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 9u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_JSON_SCHEMA);

	char bom_json[512];
	bom_json[0] = (char)0xEF;
	bom_json[1] = (char)0xBB;
	bom_json[2] = (char)0xBF;
	memcpy(bom_json + 3, good_json, sizeof(good_json));
	assert(update_manifest_sign_envelope(seed, bom_json,
										 3u + sizeof(good_json) - 1u, env,
										 sizeof(env), &env_len));
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 9u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_JSON_SCHEMA);

	char nul_json[sizeof(good_json)];
	memcpy(nul_json, good_json, sizeof(good_json) - 1u);
	nul_json[sizeof(good_json) - 2u] = '\0';
	assert(update_manifest_sign_envelope(seed, nul_json, sizeof(good_json) - 1u,
										 env, sizeof(env), &env_len));
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 9u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_JSON_SCHEMA);

	/* 8. Malformed envelope header: wrong magic, CRLF header, bad hex. */
	assert(update_manifest_sign_envelope(seed, good_json,
										 sizeof(good_json) - 1u, env,
										 sizeof(env), &env_len));
	env[0] = 'X';
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 9u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_ENVELOPE);
	env[0] = 'C';
	env[10] = 'Z';
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 9u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_ENVELOPE);

	/* CRLF header ("CWUPD1 <128-hex>\r\n<json>") must be rejected. */
	assert(update_manifest_sign_envelope(seed, good_json,
										 sizeof(good_json) - 1u, env,
										 sizeof(env), &env_len));
	char crlf_env[2048];
	memcpy(crlf_env, env, UPDATE_MANIFEST_HEADER_LEN - 1u);
	crlf_env[UPDATE_MANIFEST_HEADER_LEN - 1u] = '\r';
	crlf_env[UPDATE_MANIFEST_HEADER_LEN] = '\n';
	memcpy(crlf_env + UPDATE_MANIFEST_HEADER_LEN + 1u,
		   env + UPDATE_MANIFEST_HEADER_LEN,
		   env_len - UPDATE_MANIFEST_HEADER_LEN);
	assert(update_manifest_verify_and_parse(crlf_env, env_len + 1u, pk, "0.1.2",
											9u, 1u, &m)
		   == UPDATE_MANIFEST_ERR_ENVELOPE);
}

static void test_replay_downgrade_and_schema_rules(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);

	static const char base_json[] =
		"{"
		"\"schema_version\":1,\"release_seq\":10,\"version\":\"0.1.2.1\","
		"\"changelog\":[\"Hotfix 1\"],"
		"\"dol_url\":\"http://example.org/boot.dol\",\"dol_size\":16777216,"
		"\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\""
		"}";
	char env[2048];
	size_t env_len = 0;
	assert(update_manifest_sign_envelope(seed, base_json,
										 sizeof(base_json) - 1u, env,
										 sizeof(env), &env_len));

	struct update_manifest m;
	/* Exact 16 MiB dol_size upper bound succeeds. */
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 9u, 1u,
											&m)
		   == UPDATE_MANIFEST_OK);
	assert(m.dol_size == UPDATE_DOL_MAX_BYTES);

	/* Replay: release_seq <= current_release_seq. */
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 10u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_REPLAY);
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 11u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_REPLAY);

	/* Downgrade / same version: release_seq newer but version not newer. */
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2.1", 5u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_NOT_NEWER);
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.3", 5u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_NOT_NEWER);

	/* Prerelease candidate rejected even with higher release_seq and version. */
	static const char pre_json[] =
		"{"
		"\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3-rc.1\","
		"\"changelog\":[\"RC\"],"
		"\"dol_url\":\"http://example.org/boot.dol\",\"dol_size\":4096,"
		"\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\""
		"}";
	assert(update_manifest_sign_envelope(seed, pre_json, sizeof(pre_json) - 1u,
										 env, sizeof(env), &env_len));
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 1u, 1u,
											&m)
		   == UPDATE_MANIFEST_ERR_NOT_NEWER);

	/* Strict schema violations (all validly signed!), including \u0000 across
	 * every string field, release_seq bounds, meta_xml_* pairs, and non-ASCII URL. */
	static const char* const bad_schemas[] = {
		/* wrong schema_version */
		"{\"schema_version\":2,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		/* release_seq == 0, negative, fractional, and 2^53 (> exact double int) */
		"{\"schema_version\":1,\"release_seq\":0,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		"{\"schema_version\":1,\"release_seq\":-5,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		"{\"schema_version\":1,\"release_seq\":20.5,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		"{\"schema_version\":1,\"release_seq\":9007199254740992,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		/* \u0000 embedded NUL in version, dol_url, dol_sha256, changelog */
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\\u0000-rc.1\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\\u0000junk\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\\u0000x\"}",
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[\"ok\\u0000hidden\"],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		/* non-string changelog entry */
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[123],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		/* https & non-ASCII dol_url rejected */
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"https://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b\\u00e9.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		/* dol_size below 256-byte DOL header and above 16 MiB cap */
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":255,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":16777217,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\"}",
		/* half-present meta_xml_url OR meta_xml_sha256, and https meta_xml_url */
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\",\"meta_xml_url\":\"http://x/meta.xml\"}",
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\",\"meta_xml_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}",
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\",\"meta_xml_url\":\"https://x/meta.xml\",\"meta_xml_sha256\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}",
		/* negative / fractional min_asset_schema, wrong-type manual_update_required */
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\",\"min_asset_schema\":-1}",
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\",\"min_asset_schema\":1.5}",
		"{\"schema_version\":1,\"release_seq\":20,\"version\":\"0.1.3\",\"changelog\":[],\"dol_url\":\"http://x/b.dol\",\"dol_size\":4096,\"dol_sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\",\"manual_update_required\":\"yes\"}",
	};
	for(size_t i = 0; i < sizeof(bad_schemas) / sizeof(bad_schemas[0]); i++) {
		assert(update_manifest_sign_envelope(seed, bad_schemas[i],
											 strlen(bad_schemas[i]), env,
											 sizeof(env), &env_len));
		assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 1u,
												1u, &m)
			   == UPDATE_MANIFEST_ERR_JSON_SCHEMA);
	}
}

static void test_http_signed_manifest_error_paths(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);
	struct update_manifest m;

	/* Empty HTTP -> ERR_HTTP; 404 -> ERR_HTTP; >20 KiB -> ERR_TOO_LARGE. */
	assert(update_http_parse_signed_manifest("", 0u, pk, "0.1.2", 1u, 1u, &m)
		   == UPDATE_MANIFEST_ERR_HTTP);
	static const char r404[] = "HTTP/1.1 404 Not Found\r\n\r\nnope";
	assert(update_http_parse_signed_manifest(r404, sizeof(r404) - 1u, pk,
											 "0.1.2", 1u, 1u, &m)
		   == UPDATE_MANIFEST_ERR_HTTP);

	/* >16 KiB body inside <=20 KiB HTTP response -> ERR_TOO_LARGE (not ERR_HTTP). */
	size_t over_body_len = UPDATE_MANIFEST_MAX_BYTES + 1u;
	const char* hdr = "HTTP/1.0 200 OK\r\n\r\n";
	size_t hlen = strlen(hdr);
	char* over_http = (char*)malloc(hlen + over_body_len);
	assert(over_http != NULL);
	memcpy(over_http, hdr, hlen);
	memset(over_http + hlen, 'A', over_body_len);
	assert(update_http_parse_signed_manifest(over_http, hlen + over_body_len,
											 pk, "0.1.2", 1u, 1u, &m)
		   == UPDATE_MANIFEST_ERR_TOO_LARGE);
	free(over_http);

	/* Unprovisioned zero pubkey fails BEFORE HTTP body allocation. */
	uint8_t zero_pk[CW_ED25519_PUBKEY_SIZE];
	memset(zero_pk, 0, sizeof(zero_pk));
	assert(update_http_parse_signed_manifest(r404, sizeof(r404) - 1u, zero_pk,
											 "0.1.2", 1u, 1u, &m)
		   == UPDATE_MANIFEST_ERR_KEY_UNPROVISIONED);

	/* Bad chunk-size garbage ("5xyz\r\n") rejected as ERR_HTTP. */
	static const char bad_chunk[]
		= "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5xyz\r\nhello\r\n0\r\n\r\n";
	assert(update_http_parse_signed_manifest(bad_chunk, sizeof(bad_chunk) - 1u,
											 pk, "0.1.2", 1u, 1u, &m)
		   == UPDATE_MANIFEST_ERR_HTTP);
}

static void test_manual_only_and_apply_availability_gates(void) {
	uint8_t seed[CW_ED25519_SEED_SIZE];
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	make_test_keypair(seed, pk);

	static const char asset_bump_json[] =
		"{"
		"\"schema_version\":1,\"release_seq\":30,\"version\":\"0.2.0\","
		"\"changelog\":[\"New texture pack assets\"],"
		"\"dol_url\":\"http://example.org/boot.dol\",\"dol_size\":4096,"
		"\"dol_sha256\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\","
		"\"min_asset_schema\":2"
		"}";
	char env[2048];
	size_t env_len = 0;
	assert(update_manifest_sign_envelope(seed, asset_bump_json,
										 sizeof(asset_bump_json) - 1u, env,
										 sizeof(env), &env_len));

	struct update_manifest m;
	/* Current asset schema = 1 < min_asset_schema 2 -> manual_only = true! */
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 1u, 1u,
											&m)
		   == UPDATE_MANIFEST_OK);
	assert(m.manual_only);

	update_apply_register_hooks(dummy_start_hook, dummy_cancel_hook,
								dummy_avail_hook);
	s_avail_flag = true;
	update_notice_set_manifest(&m);
	assert(!update_apply_available());
	assert(!update_apply_request_start());

	/* manual_update_required: true alone (same asset schema) -> manual_only = true. */
	static const char manual_req_json[] =
		"{"
		"\"schema_version\":1,\"release_seq\":31,\"version\":\"0.2.1\","
		"\"changelog\":[\"Breaking manual install\"],"
		"\"dol_url\":\"http://example.org/boot.dol\",\"dol_size\":4096,"
		"\"dol_sha256\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\","
		"\"min_asset_schema\":1,"
		"\"manual_update_required\":true"
		"}";
	assert(update_manifest_sign_envelope(seed, manual_req_json,
										 sizeof(manual_req_json) - 1u, env,
										 sizeof(env), &env_len));
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 1u, 1u,
											&m)
		   == UPDATE_MANIFEST_OK);
	assert(m.manual_update_required && m.manual_only);
	update_notice_set_manifest(&m);
	assert(!update_apply_available());

	/* Current asset schema = 2 >= min_asset_schema 2 -> manual_only = false. */
	assert(update_manifest_sign_envelope(seed, asset_bump_json,
										 sizeof(asset_bump_json) - 1u, env,
										 sizeof(env), &env_len));
	assert(update_manifest_verify_and_parse(env, env_len, pk, "0.1.2", 1u, 2u,
											&m)
		   == UPDATE_MANIFEST_OK);
	assert(!m.manual_only);
	update_notice_set_manifest(&m);
	assert(update_apply_available());
	assert(update_apply_request_start());

	/* When pubkey is unprovisioned (avail hook returns false), apply hides! */
	s_avail_flag = false;
	assert(!update_apply_available());
	assert(!update_apply_request_start());

	update_notice_clear();
	update_apply_register_hooks(NULL, NULL, NULL);
}

/* Cross-language KAT: envelope produced by tools/sign_update_manifest.py using
 * RFC 8032 §7.1 Test 1 public seed, verified directly by C update_check.c. */
static void test_python_signer_interop_kat(void) {
	static const char pub_hex[]
		= "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
	static const char py_env[]
		= "CWUPD1 "
		  "87ab1572cc822e2dcfb010913ffdf26b6d496d842061b262d0296ac2d0ea8c98"
		  "ef908d27ce69e0f4d6c38382b695bbe73a86e4589e3c9d1343e3e3c0498d3807\n"
		  "{\"schema_version\":1,\"release_seq\":2,\"version\":\"0.1.2.1\","
		  "\"changelog\":[\"Python-to-C CWUPD1 interop KAT\"],"
		  "\"dol_url\":\"http://updates.example.com/cavex/0.1.2.1/boot.dol\","
		  "\"dol_size\":512,"
		  "\"dol_sha256\":\"f6248b810a7ae86243337b58296cddb846212940d89ef60c04fa08c837f245e4\"}";
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	assert(cw_hex_decode(pub_hex, pk, sizeof(pk)));

	struct update_manifest m;
	assert(update_manifest_verify_and_parse(py_env, sizeof(py_env) - 1u, pk,
											"0.1.2", 1u, 1u, &m)
		   == UPDATE_MANIFEST_OK);
	assert(strcmp(m.version, "0.1.2.1") == 0);
	assert(m.release_seq == 2u);
	assert(m.dol_size == 512u);
	assert(m.changelog_count == 1u);
	assert(strcmp(m.changelog[0], "Python-to-C CWUPD1 interop KAT") == 0);
}

int main(void) {
	test_four_part_semver_matrix();
	test_json_depth_and_structure_guards();
	test_signed_manifest_happy_paths();
	test_verify_before_parse_and_hostile_json();
	test_replay_downgrade_and_schema_rules();
	test_http_signed_manifest_error_paths();
	test_manual_only_and_apply_availability_gates();
	test_python_signer_interop_kat();
	printf("test_update_manifest: PASS\n");
	return 0;
}
