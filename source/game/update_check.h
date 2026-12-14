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

/* Opt-in update-check pure engine-core layer (Milestone 2 #78 + Wii-safe
 * signed GitHub manifest verification & 4-part SemVer bridge).
 *
 * ZERO socket or thread dependencies so CAVEX_CLIENT_SOURCES and
 * CAVEX_FRONTEND_INPUT_TEST_SOURCES build cleanly without ws2_32 or LWP.
 * The async network workers live in source/network/update_check_net.{h,c}. */

#ifndef UPDATE_CHECK_H
#define UPDATE_CHECK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "update_crypto.h"

#define UPDATE_VERSION_STR_MAX 32u
#define UPDATE_HTTP_MAX_RESPONSE_BYTES 8192u

/* Signed canonical manifest envelope limits & domain separation. */
#define UPDATE_MANIFEST_MAX_BYTES 16384u
#define UPDATE_HTTP_MAX_MANIFEST_RESPONSE_BYTES 20480u
#define UPDATE_MANIFEST_MAX_JSON_DEPTH 16u
#define UPDATE_MANIFEST_DOMAIN_PREFIX "cavex-upd-v1"
#define UPDATE_MANIFEST_DOMAIN_LEN 13u /* "cavex-upd-v1\0" incl. NUL */
#define UPDATE_MANIFEST_HEADER_PREFIX "CWUPD1 "
#define UPDATE_MANIFEST_HEADER_LEN 136u /* "CWUPD1 " (7) + 128 hex + '\n' */

#define UPDATE_MAX_SUMMARY_LINES 6u
#define UPDATE_MAX_SUMMARY_LEN 80u
#define UPDATE_MAX_URL_LEN 384u
#define UPDATE_SHA256_HEX_LEN 64u
#define UPDATE_SIG_HEX_LEN 128u
#define UPDATE_DOL_MIN_BYTES 256u                 /* exact Wii DOL header */
#define UPDATE_DOL_MAX_BYTES (16u * 1024u * 1024u) /* 16 MiB hard cap */
#define UPDATE_META_XML_MAX_BYTES (64u * 1024u)    /* 64 KiB hard cap */

/* Legacy 3-part SemVer struct (kept intact for M2 API compatibility). */
struct update_version {
	int major;
	int minor;
	int patch;
	bool prerelease;
};

/* 3-or-4-part SemVer struct for signed releases (supports 0.1.2 & 0.1.2.1). */
struct update_semver {
	uint32_t major;
	uint32_t minor;
	uint32_t patch;
	uint32_t hotfix;
	bool prerelease;
};

struct update_url {
	char host[128];
	uint16_t port;
	char path[256];
};

enum update_manifest_err {
	UPDATE_MANIFEST_OK = 0,
	UPDATE_MANIFEST_ERR_ARGS,
	UPDATE_MANIFEST_ERR_TOO_LARGE,
	UPDATE_MANIFEST_ERR_KEY_UNPROVISIONED,
	UPDATE_MANIFEST_ERR_HTTP,
	UPDATE_MANIFEST_ERR_ENVELOPE,
	UPDATE_MANIFEST_ERR_SIGNATURE,
	UPDATE_MANIFEST_ERR_JSON_DEPTH,
	UPDATE_MANIFEST_ERR_JSON_SCHEMA,
	UPDATE_MANIFEST_ERR_REPLAY,
	UPDATE_MANIFEST_ERR_NOT_NEWER,
};

struct update_manifest {
	uint32_t schema_version; /* strictly 1 */
	uint64_t release_seq;    /* strictly monotonic anti-replay counter */
	char version[UPDATE_VERSION_STR_MAX];
	char changelog[UPDATE_MAX_SUMMARY_LINES][UPDATE_MAX_SUMMARY_LEN];
	uint8_t changelog_count;
	char dol_url[UPDATE_MAX_URL_LEN];
	uint32_t dol_size;
	char dol_sha256[UPDATE_SHA256_HEX_LEN + 1u];
	bool has_meta_xml;
	char meta_xml_url[UPDATE_MAX_URL_LEN];
	char meta_xml_sha256[UPDATE_SHA256_HEX_LEN + 1u];
	uint32_t min_asset_schema;
	bool manual_update_required;
	/* True if manual_update_required || min_asset_schema > current_asset_schema */
	bool manual_only;
};

enum update_apply_state {
	UPDATE_APPLY_IDLE = 0,
	UPDATE_APPLY_DOWNLOADING,
	UPDATE_APPLY_VERIFYING,
	UPDATE_APPLY_INSTALLING,
	UPDATE_APPLY_DONE_RESTART,
	UPDATE_APPLY_CANCELLED,
	UPDATE_APPLY_ERR_NET,
	UPDATE_APPLY_ERR_HASH,
	UPDATE_APPLY_ERR_SIG,
	UPDATE_APPLY_ERR_IO,
	UPDATE_APPLY_ERR_UNAVAILABLE,
};

struct update_apply_progress {
	enum update_apply_state state;
	uint32_t bytes_done;
	uint32_t bytes_total; /* 0 when Content-Length is absent */
	char message[96];
};

/* ---- Legacy 3-part SemVer API (M2) -------------------------------------- */

bool update_version_parse(const char* text, struct update_version* out);
int update_version_compare(struct update_version a, struct update_version b);
bool update_version_is_newer(const char* current, const char* candidate);

/* ---- 3-or-4-part SemVer API (0.1.2 and 0.1.2.1 hotfixes) ---------------- */

bool update_semver_parse(const char* text, struct update_semver* out);
int update_semver_compare(struct update_semver a, struct update_semver b);
bool update_semver_is_newer(const char* current, const char* candidate);

/* ---- URL & HTTP helpers ------------------------------------------------- */

/* Parse plain HTTP URL `http://host[:port][/path]` (default port 80, default
 * path "/"). Rejects https:// with a clear diagnostic, empty host, invalid
 * ports, whitespace/control chars (CRLF guard), and oversized host/path. */
bool update_url_parse(const char* url, struct update_url* out, char* err,
					  size_t err_cap);

/* Build a clean HTTP/1.0 GET request into `out`. Returns byte length written
 * (excluding NUL) on success, or -1 on invalid args / insufficient cap. */
int update_http_build_request(const struct update_url* u,
							  const char* current_version, char* out,
							  size_t cap);

/* Validate HTTP/1.x 200 response (plain or chunked body) and extract a
 * normalized 3-part SemVer string (legacy M2 path). */
bool update_http_parse_response(const char* raw, size_t raw_len,
								char* out_version, size_t out_cap);

/* Non-recursive O(N) JSON nesting-depth scanner safe on Wii's 64 KB stack.
 * Returns true iff braces/brackets are matched and balanced (exact stack
 * matching up to 64 levels), strings are closed, and nesting never exceeds
 * max_depth. */
bool update_json_depth_within(const char* json, size_t json_len,
							  uint32_t max_depth);

/* ---- Signed canonical manifest envelope (verify-before-parse) ----------- */

/* Verify Ed25519 signature over ("cavex-upd-v1\0" || raw_json_bytes) BEFORE
 * parsing JSON, enforce <= 16 KiB size and <= 16 JSON nesting depth, validate
 * schema v1 strictly, and enforce anti-replay (release_seq > current_release_seq)
 * and anti-downgrade (version > current_version, non-prerelease).
 * Zeroes `out` on any failure. */
enum update_manifest_err update_manifest_verify_and_parse(
	const char* raw, size_t raw_len,
	const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE], const char* current_version,
	uint64_t current_release_seq, uint32_t current_asset_schema,
	struct update_manifest* out);

/* Validate HTTP/1.x 200 (plain or chunked) response and pass its decoded body
 * through update_manifest_verify_and_parse(). */
enum update_manifest_err update_http_parse_signed_manifest(
	const char* raw_http, size_t raw_http_len,
	const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE], const char* current_version,
	uint64_t current_release_seq, uint32_t current_asset_schema,
	struct update_manifest* out);

/* Build a signed `CWUPD1 <128-hex-sig>\n<json>` envelope (used by tests and
 * release tooling; dead-stripped by LTO in game builds that only verify). */
bool update_manifest_sign_envelope(const uint8_t seed[CW_ED25519_SEED_SIZE],
								   const char* json_bytes, size_t json_len,
								   char* out_env, size_t out_cap,
								   size_t* out_len);

/* ---- Main-thread-only notice & apply-progress bridge --------------------
 * MAIN-THREAD ONLY (no mutex): written by update_check_net_poll() /
 * update_apply_poll() on the main thread and read by screen_title.c on the
 * main thread. Background worker threads MUST NEVER call these functions
 * directly; they hand off results via their mutex-guarded handoff structs. */

void update_notice_set_available(const char* version);
void update_notice_set_manifest(const struct update_manifest* manifest);
void update_notice_clear(void);
bool update_notice_available(char* out_version, size_t out_cap);
bool update_notice_get_manifest(struct update_manifest* out);

typedef bool (*update_apply_start_hook_fn)(void);
typedef void (*update_apply_cancel_hook_fn)(void);
typedef bool (*update_apply_available_hook_fn)(void);

void update_apply_register_hooks(update_apply_start_hook_fn start_fn,
								 update_apply_cancel_hook_fn cancel_fn,
								 update_apply_available_hook_fn avail_fn);
bool update_apply_available(void);
bool update_apply_request_start(void);
void update_apply_request_cancel(void);
void update_apply_publish_progress(const struct update_apply_progress* p);
void update_apply_get_progress(struct update_apply_progress* out);
void update_apply_reset_progress(void);

#endif
