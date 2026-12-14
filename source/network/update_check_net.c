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

#if !defined(_WIN32) && !defined(PLATFORM_WII) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "update_check_net.h"

#include "../config.h"
#include "../game/update_check.h"
#include "../game/update_crypto.h"
#include "../platform/net_socket.h"
#include "../platform/thread.h"
#include "../platform/time.h"
#include "../util.h"
#ifdef PLATFORM_WII
#include "../platform/wii/net_bringup.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#define upd_fsync_file(f) (_commit(_fileno(f)) == 0)
#else
#include <unistd.h>
#ifdef PLATFORM_WII
int fileno(FILE* f);
int fsync(int fd);
#endif
#define upd_fsync_file(f) (fsync(fileno(f)) == 0)
#endif

/* Low priority on Wii: well below main/render (64) and local server (63),
 * matching net_bringup's priority (32). */
#define UPDATE_WORKER_PRIO 32u
#define UPDATE_NET_SLICE_MS 250u
#define UPDATE_NET_RECV_TIMEOUT_MS 8000u
#define UPDATE_NET_SHUTDOWN_WAIT_MS 600u
#define UPDATE_NET_RECV_CHUNK 1024u

#define UPDATE_APPLY_CHUNK_BYTES 16384u
#define UPDATE_APPLY_HDR_MAX_BYTES 4096u
#define UPDATE_APPLY_STALL_TIMEOUT_MS 20000u   /* 20 s inactivity stall */
#define UPDATE_APPLY_TOTAL_TIMEOUT_MS 600000u  /* 10 min hard ceiling */
#define UPDATE_APPLY_PATH_MAX 512u

/* Compiled-in release Ed25519 public key (32 bytes).
 * Rotated offline via tools/sign_update_manifest.py keygen (2026-12-07, B3);
 * private seed lives exclusively outside git in _persist/updater-keys/.
 * Hex: 1fbf556cb3aafb462f90d8228fe25dd733211ccfef7da59f887476ac4b6823d6
 * When all-zero (or equal to the public zero-seed key), update_apply_available()
 * returns false (hiding "Update Now") and update_apply_start*() fails closed. */
static const uint8_t s_release_ed25519_pubkey[CW_ED25519_PUBKEY_SIZE] = {
	0x1f, 0xbf, 0x55, 0x6c, 0xb3, 0xaa, 0xfb, 0x46,
	0x2f, 0x90, 0xd8, 0x22, 0x8f, 0xe2, 0x5d, 0xd7,
	0x33, 0x21, 0x1c, 0xcf, 0xef, 0x7d, 0xa5, 0x9f,
	0x88, 0x74, 0x76, 0xac, 0x4b, 0x68, 0x23, 0xd6,
};

static bool apply_pubkey_is_provisioned(
	const uint8_t pk[CW_ED25519_PUBKEY_SIZE]) {
	static const uint8_t zero_seed_pk[CW_ED25519_PUBKEY_SIZE] = {
		0x3b, 0x6a, 0x27, 0xbc, 0xce, 0xb6, 0xa4, 0x2d,
		0x62, 0xa3, 0xa8, 0xd0, 0x2a, 0x6f, 0x0d, 0x73,
		0x65, 0x32, 0x15, 0x77, 0x1d, 0xe2, 0x43, 0xa6,
		0x3a, 0xc0, 0x48, 0xa1, 0x8b, 0x59, 0xda, 0x29,
	};
	if(cw_ed25519_pubkey_is_zero(pk))
		return false;
	if(memcmp(pk, zero_seed_pk, CW_ED25519_PUBKEY_SIZE) == 0)
		return false;
	return true;
}

#if defined(CAVEWII_TESTING)
static bool s_test_pubkey_set;
static uint8_t s_test_pubkey[CW_ED25519_PUBKEY_SIZE];
static char s_test_home_dir[256];
static bool s_test_release_seq_set;
static uint64_t s_test_release_seq;
static bool s_test_asset_schema_set;
static uint32_t s_test_asset_schema;
static uint32_t s_test_stall_timeout_ms;
static enum update_apply_test_fault s_test_fault;
static uint32_t s_test_finish_delay_ms;
#endif

#if CW_TEST_PROFILES
static bool s_rig_pubkey_set;
static uint8_t s_rig_pubkey[CW_ED25519_PUBKEY_SIZE];

bool update_check_net_set_rig_pubkey(
	const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE]) {
	if(!pubkey || !apply_pubkey_is_provisioned(pubkey))
		return false;
	memcpy(s_rig_pubkey, pubkey, CW_ED25519_PUBKEY_SIZE);
	s_rig_pubkey_set = true;
	return true;
}

void update_check_net_clear_rig_pubkey(void) {
	s_rig_pubkey_set = false;
	memset(s_rig_pubkey, 0, sizeof(s_rig_pubkey));
}
#endif

static void active_pubkey(uint8_t out[CW_ED25519_PUBKEY_SIZE]) {
#if defined(CAVEWII_TESTING)
	if(s_test_pubkey_set) {
		memcpy(out, s_test_pubkey, CW_ED25519_PUBKEY_SIZE);
		return;
	}
#endif
#if CW_TEST_PROFILES
	if(s_rig_pubkey_set) {
		memcpy(out, s_rig_pubkey, CW_ED25519_PUBKEY_SIZE);
		return;
	}
#endif
	memcpy(out, s_release_ed25519_pubkey, CW_ED25519_PUBKEY_SIZE);
}

static uint64_t active_release_seq(void) {
#if defined(CAVEWII_TESTING)
	if(s_test_release_seq_set)
		return s_test_release_seq;
#endif
	return CW_APP_RELEASE_SEQ;
}

static uint32_t active_asset_schema(void) {
#if defined(CAVEWII_TESTING)
	if(s_test_asset_schema_set)
		return s_test_asset_schema;
#endif
	return CW_APP_ASSET_SCHEMA;
}

static uint32_t active_stall_timeout_ms(void) {
#if defined(CAVEWII_TESTING)
	if(s_test_stall_timeout_ms > 0)
		return s_test_stall_timeout_ms;
#endif
	return UPDATE_APPLY_STALL_TIMEOUT_MS;
}

static const char* active_home_dir(void) {
#if defined(CAVEWII_TESTING)
	if(s_test_home_dir[0])
		return s_test_home_dir;
#endif
	return storage_home();
}

bool update_apply_is_provisioned(void) {
#if !defined(PLATFORM_WII) && !defined(CAVEWII_TESTING)
	/* Non-test PC builds cannot flash Wii boot.dol into sd:/apps/... */
	return false;
#else
	uint8_t pk[CW_ED25519_PUBKEY_SIZE];
	active_pubkey(pk);
	return apply_pubkey_is_provisioned(pk);
#endif
}

/* ---- Boot cleanup & Wii DOL binary header validation -------------------- */

static bool path_exists(const char* path) {
	struct stat st;
	return path && path[0] && stat(path, &st) == 0;
}

static bool format_path_ok(char* out, size_t cap, const char* dir,
						   const char* leaf) {
	int n = snprintf(out, cap, "%s/%s", dir, leaf);
	return n > 0 && (size_t)n < cap;
}

static void apply_sync_committed_path(const char* path) {
	/* Reopen and fsync after rename to flush FAT directory entry on Wii libfat
	 * (same pattern as achievements_persist.c:sync_committed). */
	FILE* f = fopen(path, "rb+");
	if(!f)
		return;
	(void)upd_fsync_file(f);
	(void)fclose(f);
}

static void recover_or_remove_prev(const char* dir, const char* main_name,
								   const char* prev_name) {
	char p_main[UPDATE_APPLY_PATH_MAX];
	char p_prev[UPDATE_APPLY_PATH_MAX];
	if(!format_path_ok(p_main, sizeof(p_main), dir, main_name)
	   || !format_path_ok(p_prev, sizeof(p_prev), dir, prev_name)
	   || !path_exists(p_prev))
		return;
	if(!path_exists(p_main)) {
		/* Power cut occurred inside the tiny rename window: recover & flush! */
		if(rename(p_prev, p_main) == 0)
			apply_sync_committed_path(p_main);
	} else {
		(void)remove(p_prev);
	}
}

void update_cleanup_stale_temps(const char* home_dir) {
	if(!home_dir || !home_dir[0])
		return;

	char p_tmp[UPDATE_APPLY_PATH_MAX];
	if(format_path_ok(p_tmp, sizeof(p_tmp), home_dir, "boot.dol.tmp"))
		(void)remove(p_tmp);
	if(format_path_ok(p_tmp, sizeof(p_tmp), home_dir, "boot.dol.bak.tmp"))
		(void)remove(p_tmp);
	if(format_path_ok(p_tmp, sizeof(p_tmp), home_dir, "meta.xml.tmp"))
		(void)remove(p_tmp);

	recover_or_remove_prev(home_dir, "boot.dol", "boot.dol.prev");
	recover_or_remove_prev(home_dir, "meta.xml", "meta.xml.prev");
}

static uint32_t read_be32(const uint8_t* p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
		| ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static bool addr_in_wii_ram(uint32_t addr, uint32_t size) {
	if(size == 0)
		return false;
	/* MEM1 cached above Wii exception vectors / OS globals (0x80003100..0x81800000). */
	if(addr >= 0x80003100u && addr < 0x81800000u)
		return size <= (0x81800000u - addr);
	/* MEM2 cached (0x90000000..0x94000000). */
	if(addr >= 0x90000000u && addr < 0x94000000u)
		return size <= (0x94000000u - addr);
	return false;
}

bool update_dol_header_valid(const uint8_t hdr[256], uint32_t file_size) {
	if(!hdr || file_size < UPDATE_DOL_MIN_BYTES
	   || file_size > UPDATE_DOL_MAX_BYTES)
		return false;

	uint32_t entry = read_be32(hdr + 0xE0u);
	if((entry & 3u) != 0 || !addr_in_wii_ram(entry, 4u))
		return false;

	unsigned text_sections = 0;
	bool entry_in_text = false;
	uint32_t range_start[18];
	uint32_t range_end[18];
	unsigned range_count = 0;
	for(unsigned i = 0; i < 18u; i++) {
		uint32_t off = read_be32(hdr + i * 4u);
		uint32_t addr = read_be32(hdr + 0x48u + i * 4u);
		uint32_t sz = read_be32(hdr + 0x90u + i * 4u);
		if(sz == 0)
			continue;
		if(off < 0x100u || off > file_size || sz > file_size - off)
			return false;
		if(!addr_in_wii_ram(addr, sz))
			return false;
		uint32_t end = addr + sz;
		for(unsigned r = 0; r < range_count; r++) {
			if(addr < range_end[r] && range_start[r] < end)
				return false;
		}
		range_start[range_count] = addr;
		range_end[range_count] = end;
		range_count++;
		if(i < 7u) {
			text_sections++;
			if(sz >= 4u && entry >= addr && (entry - addr) <= sz - 4u)
				entry_in_text = true;
		}
	}
	if(text_sections == 0 || !entry_in_text)
		return false;

	uint32_t bss_addr = read_be32(hdr + 0xD8u);
	uint32_t bss_size = read_be32(hdr + 0xDCu);
	if(bss_size > 0) {
		if(!addr_in_wii_ram(bss_addr, bss_size))
			return false;
		uint32_t bss_end = bss_addr + bss_size;
		for(unsigned r = 0; r < range_count; r++) {
			if(bss_addr < range_end[r] && range_start[r] < bss_end)
				return false;
		}
	}

	return true;
}

/* ---- Manifest check worker state ---------------------------------------- */

enum update_net_state {
	UPDATE_NET_IDLE = 0,
	UPDATE_NET_WAIT_BRINGUP,
	UPDATE_NET_RUNNING,
	UPDATE_NET_DONE,
};

struct update_check_handoff {
	struct thread_mutex lock;
	int refs;
	bool done;
	bool abandoned;
	bool ok;
	bool has_manifest;
	struct update_url url;
	char current_version[UPDATE_VERSION_STR_MAX];
	uint64_t current_release_seq;
	uint32_t current_asset_schema;
	uint8_t pubkey[CW_ED25519_PUBKEY_SIZE];
	bool pubkey_provisioned;
	char found_version[UPDATE_VERSION_STR_MAX];
	struct update_manifest found_manifest;
};

static enum update_net_state s_state;
static struct thread s_worker;
static struct update_check_handoff* s_handoff;
static struct update_url s_pending_url;
static char s_current_version[UPDATE_VERSION_STR_MAX];

static void update_handoff_unref(struct update_check_handoff* h) {
	if(!h)
		return;
	thread_mutex_lock(&h->lock);
	bool last = (--h->refs == 0);
	thread_mutex_unlock(&h->lock);
	if(last) {
		thread_mutex_destroy(&h->lock);
		free(h);
	}
}

static bool update_handoff_is_abandoned(struct update_check_handoff* h) {
	thread_mutex_lock(&h->lock);
	bool ab = h->abandoned;
	thread_mutex_unlock(&h->lock);
	return ab;
}

static void* update_check_worker(void* arg) {
	struct update_check_handoff* h = (struct update_check_handoff*)arg;
	bool ok = false;
	bool has_manifest = false;
	char found_ver[UPDATE_VERSION_STR_MAX];
	found_ver[0] = '\0';
	struct update_manifest* found_m
		= (struct update_manifest*)calloc(1, sizeof(*found_m));

	char req[640];
	int req_len = update_http_build_request(&h->url, h->current_version, req,
											sizeof(req));
	char* resp = (req_len > 0 && found_m)
		? (char*)malloc(UPDATE_HTTP_MAX_MANIFEST_RESPONSE_BYTES + 1u)
		: NULL;

	if(resp && !update_handoff_is_abandoned(h)) {
		char err[64];
		bool session = net_socket_platform_init(err, sizeof(err));
		if(session) {
			net_socket_t sock = update_handoff_is_abandoned(h)
				? NET_SOCKET_INVALID
				: net_socket_connect(h->url.host, h->url.port, err,
									 sizeof(err));
			if(sock != NET_SOCKET_INVALID) {
				ptime_t deadline
					= time_add_ms(time_get(), UPDATE_NET_RECV_TIMEOUT_MS);
				int sent = 0;
				while(sent < req_len && !update_handoff_is_abandoned(h)
					  && !time_reached(time_get(), deadline)) {
					int n = net_socket_send(sock, req + sent,
											(size_t)(req_len - sent));
					if(n <= 0)
						break;
					sent += n;
				}

				if(sent == req_len) {
					size_t total = 0;
					bool io_err = false;
					bool oversized = false;
					while(total < UPDATE_HTTP_MAX_MANIFEST_RESPONSE_BYTES + 1u) {
						if(update_handoff_is_abandoned(h)
						   || time_reached(time_get(), deadline)) {
							io_err = true;
							break;
						}
						size_t want
							= (UPDATE_HTTP_MAX_MANIFEST_RESPONSE_BYTES + 1u)
							- total;
						if(want > UPDATE_NET_RECV_CHUNK)
							want = UPDATE_NET_RECV_CHUNK;
						int r = net_socket_receive_timeout(sock, resp + total,
														   want,
														   UPDATE_NET_SLICE_MS);
						if(r == NET_SOCKET_WOULDBLOCK)
							continue;
						if(r == 0)
							break;
						if(r < 0) {
							io_err = true;
							break;
						}
						total += (size_t)r;
						if(total > UPDATE_HTTP_MAX_MANIFEST_RESPONSE_BYTES) {
							oversized = true;
							break;
						}
					}
					if(!io_err && !oversized && total > 0) {
						if(h->pubkey_provisioned) {
							/* When a release pubkey is provisioned, NEVER fall
							 * back to unsigned legacy notices (blocks MITM
							 * banner spoofing / downgrade). */
							if(update_http_parse_signed_manifest(
								   resp, total, h->pubkey, h->current_version,
								   h->current_release_seq,
								   h->current_asset_schema, found_m)
							   == UPDATE_MANIFEST_OK) {
								ok = true;
								has_manifest = true;
								snprintf(found_ver, sizeof(found_ver), "%s",
										 found_m->version);
							}
						} else if(total <= UPDATE_HTTP_MAX_RESPONSE_BYTES
								  && update_http_parse_response(
										 resp, total, found_ver,
										 sizeof(found_ver))) {
							/* Unprovisioned read-only legacy notice (never
							 * enables automatic .dol install). */
							ok = true;
							has_manifest = false;
						}
					}
				}
				net_socket_close(sock);
			}
			net_socket_platform_cleanup();
		}
	}

	free(resp);

	thread_mutex_lock(&h->lock);
	if(!h->abandoned && ok) {
		h->ok = true;
		h->has_manifest = has_manifest;
		snprintf(h->found_version, sizeof(h->found_version), "%s", found_ver);
		if(has_manifest && found_m)
			h->found_manifest = *found_m;
	}
	h->done = true;
	thread_mutex_unlock(&h->lock);
	free(found_m);
	update_handoff_unref(h);
	return NULL;
}

static void update_spawn_worker(void) {
	struct update_check_handoff* h
		= (struct update_check_handoff*)calloc(1, sizeof(*h));
	if(!h) {
		s_state = UPDATE_NET_DONE;
		return;
	}
	if(!thread_mutex_init(&h->lock)) {
		free(h);
		s_state = UPDATE_NET_DONE;
		return;
	}
	h->refs = 2; /* 1 for main thread, 1 for worker thread */
	h->url = s_pending_url;
	snprintf(h->current_version, sizeof(h->current_version), "%s",
			 s_current_version);
	h->current_release_seq = active_release_seq();
	h->current_asset_schema = active_asset_schema();
	active_pubkey(h->pubkey);
	h->pubkey_provisioned = apply_pubkey_is_provisioned(h->pubkey);

	memset(&s_worker, 0, sizeof(s_worker));
	if(!thread_spawn_disposable(&s_worker, update_check_worker, h,
								UPDATE_WORKER_PRIO)) {
		thread_mutex_destroy(&h->lock);
		free(h);
		s_state = UPDATE_NET_DONE;
		return;
	}

	s_handoff = h;
	s_state = UPDATE_NET_RUNNING;
}

/* ---- Signed HBC-safe .dol apply worker ---------------------------------- */

enum update_apply_worker_phase {
	APPLY_PHASE_IDLE = 0,
	APPLY_PHASE_WAIT_BRINGUP,
	APPLY_PHASE_RUNNING,
};

struct update_apply_handoff {
	struct thread_mutex lock;
	int refs;
	bool done;
	bool cancelled;
	bool installing;
	struct update_url dol_url;
	struct update_url meta_url;
	struct update_manifest manifest;
	char current_version[UPDATE_VERSION_STR_MAX];
	char home_dir[256];
	uint8_t pubkey[CW_ED25519_PUBKEY_SIZE];
	uint32_t stall_timeout_ms;
#if defined(CAVEWII_TESTING)
	enum update_apply_test_fault fault;
	uint32_t finish_delay_ms;
#endif
	struct update_apply_progress progress;
};

static enum update_apply_worker_phase s_apply_phase;
static struct thread s_apply_worker;
static struct update_apply_handoff* s_apply_handoff;
static struct update_apply_progress s_apply_last;
static struct update_manifest s_apply_pending_manifest;
static struct update_url s_apply_pending_dol_url;
static struct update_url s_apply_pending_meta_url;

static void apply_handoff_unref(struct update_apply_handoff* h) {
	if(!h)
		return;
	thread_mutex_lock(&h->lock);
	bool last = (--h->refs == 0);
	thread_mutex_unlock(&h->lock);
	if(last) {
		thread_mutex_destroy(&h->lock);
		free(h);
	}
}

static bool apply_handoff_is_cancelled(struct update_apply_handoff* h) {
	thread_mutex_lock(&h->lock);
	bool c = h->cancelled;
	thread_mutex_unlock(&h->lock);
	return c;
}

static void apply_handoff_set_progress(struct update_apply_handoff* h,
									   enum update_apply_state state,
									   uint32_t done_bytes,
									   uint32_t total_bytes, const char* msg) {
	thread_mutex_lock(&h->lock);
	h->progress.state = state;
	h->progress.bytes_done = done_bytes;
	h->progress.bytes_total = total_bytes;
	snprintf(h->progress.message, sizeof(h->progress.message), "%s",
			 msg ? msg : "");
	thread_mutex_unlock(&h->lock);
}

static char apply_ascii_tolower(char c) {
	if(c >= 'A' && c <= 'Z')
		return (char)(c - 'A' + 'a');
	return c;
}

static bool apply_prefix_ci(const char* s, size_t len, const char* prefix) {
	size_t plen = strlen(prefix);
	if(len < plen)
		return false;
	for(size_t i = 0; i < plen; i++) {
		if(apply_ascii_tolower(s[i]) != apply_ascii_tolower(prefix[i]))
			return false;
	}
	return true;
}

static bool apply_find_header_end(const char* raw, size_t raw_len,
								  size_t* out_hdr_len, size_t* out_body_off) {
	for(size_t i = 0; i + 1 < raw_len; i++) {
		if(i + 3 < raw_len && raw[i] == '\r' && raw[i + 1] == '\n'
		   && raw[i + 2] == '\r' && raw[i + 3] == '\n') {
			*out_hdr_len = i;
			*out_body_off = i + 4;
			return true;
		}
		if(raw[i] == '\n' && raw[i + 1] == '\n') {
			*out_hdr_len = i;
			*out_body_off = i + 2;
			return true;
		}
	}
	return false;
}

static bool apply_status_is_200(const char* line, size_t len) {
	if(len < 12)
		return false;
	if(memcmp(line, "HTTP/1.", 7) != 0)
		return false;
	if(line[7] != '0' && line[7] != '1')
		return false;
	size_t i = 8;
	if(i >= len || line[i] != ' ')
		return false;
	while(i < len && line[i] == ' ')
		i++;
	if(i + 3 > len)
		return false;
	if(line[i] != '2' || line[i + 1] != '0' || line[i + 2] != '0')
		return false;
	i += 3;
	return i == len || line[i] == ' ' || line[i] == '\t';
}

static bool apply_parse_headers(const char* hdr, size_t hdr_len,
								uint32_t max_bytes, bool* out_has_cl,
								uint32_t* out_cl) {
	*out_has_cl = false;
	*out_cl = 0;

	size_t pos = 0;
	bool first_line = true;
	while(pos < hdr_len) {
		size_t line_start = pos;
		while(pos < hdr_len && hdr[pos] != '\n')
			pos++;
		size_t line_end = pos;
		if(line_end > line_start && hdr[line_end - 1] == '\r')
			line_end--;
		if(pos < hdr_len && hdr[pos] == '\n')
			pos++;

		size_t line_len = line_end - line_start;
		if(first_line) {
			first_line = false;
			if(!apply_status_is_200(hdr + line_start, line_len))
				return false;
			continue;
		}

		if(apply_prefix_ci(hdr + line_start, line_len, "Transfer-Encoding:"))
			return false; /* plain HTTP/1.0 binary transfer only */

		if(apply_prefix_ci(hdr + line_start, line_len, "Content-Length:")) {
			if(*out_has_cl)
				return false; /* reject duplicate Content-Length */
			const char* p = hdr + line_start + 15;
			const char* end = hdr + line_end;
			while(p < end && (*p == ' ' || *p == '\t'))
				p++;
			while(end > p && (end[-1] == ' ' || end[-1] == '\t'))
				end--;
			if(p >= end)
				return false;
			uint64_t val = 0;
			while(p < end) {
				if(*p < '0' || *p > '9')
					return false;
				val = val * 10u + (uint64_t)(*p - '0');
				if(val > max_bytes)
					return false;
				p++;
			}
			if(val == 0)
				return false;
			*out_has_cl = true;
			*out_cl = (uint32_t)val;
		}
	}
	return !first_line;
}

static int apply_build_http_request(const struct update_url* u,
									const char* current_version, char* out,
									size_t cap) {
	if(!out || cap == 0 || !u || !u->host[0] || u->port == 0
	   || u->path[0] != '/')
		return -1;
	char clean_ver[UPDATE_VERSION_STR_MAX];
	size_t vi = 0;
	if(current_version) {
		for(size_t i = 0; current_version[i] && vi + 1 < sizeof(clean_ver); i++) {
			unsigned char ch = (unsigned char)current_version[i];
			if(ch >= 0x21u && ch <= 0x7Eu)
				clean_ver[vi++] = (char)ch;
		}
	}
	clean_ver[vi] = '\0';
	const char* ver = clean_ver[0] ? clean_ver : "0.0.0";
	int n;
	if(u->port == 80) {
		n = snprintf(out, cap,
					 "GET %s HTTP/1.0\r\n"
					 "Host: %s\r\n"
					 "User-Agent: CavEX/%s\r\n"
					 "Accept: application/octet-stream, */*\r\n"
					 "Connection: close\r\n"
					 "\r\n",
					 u->path, u->host, ver);
	} else {
		n = snprintf(out, cap,
					 "GET %s HTTP/1.0\r\n"
					 "Host: %s:%u\r\n"
					 "User-Agent: CavEX/%s\r\n"
					 "Accept: application/octet-stream, */*\r\n"
					 "Connection: close\r\n"
					 "\r\n",
					 u->path, u->host, (unsigned)u->port, ver);
	}
	if(n < 0 || (size_t)n >= cap)
		return -1;
	return n;
}

static bool apply_sync_and_close(FILE* f) {
	if(!f)
		return false;
	bool ok = (fflush(f) == 0) && upd_fsync_file(f);
	if(fclose(f) != 0)
		ok = false;
	return ok;
}

static bool apply_copy_file_durable(struct update_apply_handoff* h,
									const char* src_path, const char* dst_path,
									uint8_t* io_buf, size_t io_buf_cap) {
	FILE* in = fopen(src_path, "rb");
	if(!in)
		return false;
	FILE* out = fopen(dst_path, "wb");
	if(!out) {
		fclose(in);
		return false;
	}

	uint64_t copied = 0;
	bool ok = true;
	for(;;) {
		if(apply_handoff_is_cancelled(h)) {
			ok = false;
			break;
		}
		size_t n = fread(io_buf, 1, io_buf_cap, in);
		if(n > 0) {
			if(fwrite(io_buf, 1, n, out) != n) {
				ok = false;
				break;
			}
			copied += (uint64_t)n;
			if(copied > UPDATE_DOL_MAX_BYTES) {
				ok = false;
				break;
			}
		}
		if(n < io_buf_cap) {
			if(ferror(in))
				ok = false;
			break;
		}
	}

	fclose(in);
	if(!apply_sync_and_close(out))
		ok = false;

	if(ok) {
		struct stat st_src, st_dst;
		if(stat(src_path, &st_src) != 0 || stat(dst_path, &st_dst) != 0
		   || st_src.st_size != st_dst.st_size) {
			ok = false;
		}
	}
	if(!ok)
		(void)remove(dst_path);
	return ok;
}

enum apply_dl_res {
	APPLY_DL_OK = 0,
	APPLY_DL_CANCELLED,
	APPLY_DL_ERR_NET,
	APPLY_DL_ERR_IO,
};

/* Download one plain-HTTP/1.0 file to dst_path using 250 ms cancel slices,
 * stall_timeout_ms inactivity detection, and total_deadline hard ceiling.
 * If exact_expected_size > 0, enforces exact byte count match. */
static enum apply_dl_res apply_download_file(
	struct update_apply_handoff* h, const struct update_url* url,
	const char* dst_path, uint32_t max_bytes, uint32_t exact_expected_size,
	bool report_progress, char* hdr_buf, uint8_t* chunk_buf,
	ptime_t total_deadline, uint32_t* out_written,
	uint8_t out_sha256[CW_SHA256_DIGEST_SIZE]) {
	*out_written = 0;

	char req[640];
	int req_len = apply_build_http_request(url, h->current_version, req,
										   sizeof(req));
	if(req_len <= 0)
		return APPLY_DL_ERR_NET;

	char sock_err[64];
	net_socket_t sock = apply_handoff_is_cancelled(h)
		? NET_SOCKET_INVALID
		: net_socket_connect(url->host, url->port, sock_err, sizeof(sock_err));
	if(sock == NET_SOCKET_INVALID)
		return apply_handoff_is_cancelled(h) ? APPLY_DL_CANCELLED
											 : APPLY_DL_ERR_NET;

	int sent = 0;
	while(sent < req_len) {
		if(apply_handoff_is_cancelled(h)) {
			net_socket_close(sock);
			return APPLY_DL_CANCELLED;
		}
		if(time_reached(time_get(), total_deadline)) {
			net_socket_close(sock);
			return APPLY_DL_ERR_NET;
		}
		int w = net_socket_send(sock, req + sent, (size_t)(req_len - sent));
		if(w <= 0) {
			net_socket_close(sock);
			return APPLY_DL_ERR_NET;
		}
		sent += w;
	}

	/* Read HTTP headers in 250 ms cancel slices. */
	size_t hdr_got = 0;
	size_t hdr_len = 0;
	size_t body_off = 0;
	bool hdr_found = false;
	ptime_t stall_deadline = time_add_ms(time_get(), h->stall_timeout_ms);

	while(hdr_got < UPDATE_APPLY_HDR_MAX_BYTES) {
		if(apply_handoff_is_cancelled(h)) {
			net_socket_close(sock);
			return APPLY_DL_CANCELLED;
		}
		if(time_reached(time_get(), total_deadline)
		   || time_reached(time_get(), stall_deadline)) {
			net_socket_close(sock);
			return APPLY_DL_ERR_NET;
		}
		int r = net_socket_receive_timeout(sock, hdr_buf + hdr_got,
										   UPDATE_APPLY_HDR_MAX_BYTES - hdr_got,
										   UPDATE_NET_SLICE_MS);
		if(r == NET_SOCKET_WOULDBLOCK)
			continue;
		if(r <= 0)
			break;
		hdr_got += (size_t)r;
		stall_deadline = time_add_ms(time_get(), h->stall_timeout_ms);
		if(apply_find_header_end(hdr_buf, hdr_got, &hdr_len, &body_off)) {
			hdr_found = true;
			break;
		}
	}

	bool has_cl = false;
	uint32_t content_len = 0;
	if(!hdr_found
	   || !apply_parse_headers(hdr_buf, hdr_len, max_bytes, &has_cl,
							   &content_len)) {
		net_socket_close(sock);
		return APPLY_DL_ERR_NET;
	}
	if(exact_expected_size > 0 && has_cl && content_len != exact_expected_size) {
		net_socket_close(sock);
		return APPLY_DL_ERR_NET;
	}

	FILE* fp = fopen(dst_path, "wb");
	if(!fp) {
		net_socket_close(sock);
		return APPLY_DL_ERR_IO;
	}

	struct cw_sha256_ctx sha;
	cw_sha256_init(&sha);
	uint32_t bytes_written = 0;
	uint32_t progress_total = exact_expected_size ? exact_expected_size
												  : content_len;
	enum apply_dl_res res = APPLY_DL_OK;

	/* Write any body bytes already buffered after HTTP headers. */
	size_t pre_len = hdr_got - body_off;
	if(pre_len > 0) {
		if(pre_len > max_bytes || (has_cl && pre_len > content_len)
		   || (exact_expected_size > 0 && pre_len > exact_expected_size)) {
			res = APPLY_DL_ERR_NET;
		} else if(fwrite(hdr_buf + body_off, 1, pre_len, fp) != pre_len) {
			res = APPLY_DL_ERR_IO;
		} else {
			cw_sha256_update(&sha, hdr_buf + body_off, pre_len);
			bytes_written += (uint32_t)pre_len;
		}
	}

	if(report_progress && res == APPLY_DL_OK) {
		apply_handoff_set_progress(h, UPDATE_APPLY_DOWNLOADING, bytes_written,
								   progress_total, "Downloading update...");
	}

	/* Stream remaining body in 250 ms cancel slices. Stop immediately once
	 * Content-Length bytes arrive so HTTP/1.1 keep-alive proxies never stall. */
	while(res == APPLY_DL_OK && !(has_cl && bytes_written >= content_len)) {
		if(apply_handoff_is_cancelled(h)) {
			res = APPLY_DL_CANCELLED;
			break;
		}
		if(time_reached(time_get(), total_deadline)
		   || time_reached(time_get(), stall_deadline)) {
			res = APPLY_DL_ERR_NET;
			break;
		}
		size_t want = UPDATE_APPLY_CHUNK_BYTES;
		if(has_cl && (size_t)(content_len - bytes_written) < want)
			want = (size_t)(content_len - bytes_written);
		int r = net_socket_receive_timeout(sock, chunk_buf, want,
										   UPDATE_NET_SLICE_MS);
		if(r == NET_SOCKET_WOULDBLOCK)
			continue;
		if(r == 0)
			break;
		if(r < 0) {
			res = APPLY_DL_ERR_NET;
			break;
		}
		stall_deadline = time_add_ms(time_get(), h->stall_timeout_ms);
		if((uint32_t)r > max_bytes - bytes_written
		   || (exact_expected_size > 0
			   && (uint32_t)r > exact_expected_size - bytes_written)) {
			res = APPLY_DL_ERR_NET;
			break;
		}
		if(fwrite(chunk_buf, 1, (size_t)r, fp) != (size_t)r) {
			res = APPLY_DL_ERR_IO;
			break;
		}
		cw_sha256_update(&sha, chunk_buf, (size_t)r);
		bytes_written += (uint32_t)r;
		if(report_progress) {
			apply_handoff_set_progress(h, UPDATE_APPLY_DOWNLOADING,
									   bytes_written, progress_total,
									   "Downloading update...");
		}
	}

	net_socket_close(sock);

	if(!apply_sync_and_close(fp)) {
		if(res == APPLY_DL_OK)
			res = APPLY_DL_ERR_IO;
	}

	if(res == APPLY_DL_OK) {
		if(bytes_written == 0
		   || (has_cl && bytes_written != content_len)
		   || (exact_expected_size > 0 && bytes_written != exact_expected_size)) {
			res = APPLY_DL_ERR_NET;
		}
	}

	if(res != APPLY_DL_OK) {
		(void)remove(dst_path);
		return res;
	}

	cw_sha256_final(&sha, out_sha256);
	*out_written = bytes_written;
	return APPLY_DL_OK;
}

static bool apply_readback_verify(struct update_apply_handoff* h,
								  const char* path, uint8_t* io_buf,
								  size_t io_buf_cap, uint32_t expected_bytes,
								  bool validate_dol_hdr,
								  const uint8_t expected_sha[CW_SHA256_DIGEST_SIZE]) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;

	struct cw_sha256_ctx ctx;
	cw_sha256_init(&ctx);
	uint8_t dol_hdr[256];
	size_t hdr_got = 0;
	uint32_t total = 0;

	for(;;) {
		if(apply_handoff_is_cancelled(h)) {
			fclose(f);
			return false;
		}
		size_t n = fread(io_buf, 1, io_buf_cap, f);
		if(n > 0) {
			if(n > UPDATE_DOL_MAX_BYTES - total) {
				fclose(f);
				return false;
			}
			if(validate_dol_hdr && hdr_got < sizeof(dol_hdr)) {
				size_t take = sizeof(dol_hdr) - hdr_got;
				if(take > n)
					take = n;
				memcpy(dol_hdr + hdr_got, io_buf, take);
				hdr_got += take;
			}
			cw_sha256_update(&ctx, io_buf, n);
			total += (uint32_t)n;
		}
		if(n < io_buf_cap) {
			if(ferror(f)) {
				fclose(f);
				return false;
			}
			break;
		}
	}
	fclose(f);

	if(total != expected_bytes)
		return false;
	if(validate_dol_hdr
	   && (hdr_got < sizeof(dol_hdr)
		   || !update_dol_header_valid(dol_hdr, total)))
		return false;

	uint8_t actual_sha[CW_SHA256_DIGEST_SIZE];
	cw_sha256_final(&ctx, actual_sha);
	return memcmp(actual_sha, expected_sha, CW_SHA256_DIGEST_SIZE) == 0;
}

static void* update_apply_worker(void* arg) {
	struct update_apply_handoff* h = (struct update_apply_handoff*)arg;

	char p_dol[UPDATE_APPLY_PATH_MAX];
	char p_dol_tmp[UPDATE_APPLY_PATH_MAX];
	char p_dol_prev[UPDATE_APPLY_PATH_MAX];
	char p_bak[UPDATE_APPLY_PATH_MAX];
	char p_bak_tmp[UPDATE_APPLY_PATH_MAX];
	char p_meta[UPDATE_APPLY_PATH_MAX];
	char p_meta_tmp[UPDATE_APPLY_PATH_MAX];
	char p_meta_prev[UPDATE_APPLY_PATH_MAX];

	char* hdr_buf = NULL;
	uint8_t* chunk_buf = NULL;
	bool net_inited = false;
	bool meta_staged = false;

	/* Fail closed if pubkey unprovisioned or manifest is manual-only. */
	if(!apply_pubkey_is_provisioned(h->pubkey) || h->manifest.manual_only
	   || h->manifest.manual_update_required) {
		apply_handoff_set_progress(h, UPDATE_APPLY_ERR_UNAVAILABLE, 0, 0,
								   "Automatic update unavailable.");
		goto finish;
	}

	if(!format_path_ok(p_dol, sizeof(p_dol), h->home_dir, "boot.dol")
	   || !format_path_ok(p_dol_tmp, sizeof(p_dol_tmp), h->home_dir,
						  "boot.dol.tmp")
	   || !format_path_ok(p_dol_prev, sizeof(p_dol_prev), h->home_dir,
						  "boot.dol.prev")
	   || !format_path_ok(p_bak, sizeof(p_bak), h->home_dir, "boot.dol.bak")
	   || !format_path_ok(p_bak_tmp, sizeof(p_bak_tmp), h->home_dir,
						  "boot.dol.bak.tmp")
	   || !format_path_ok(p_meta, sizeof(p_meta), h->home_dir, "meta.xml")
	   || !format_path_ok(p_meta_tmp, sizeof(p_meta_tmp), h->home_dir,
						  "meta.xml.tmp")
	   || !format_path_ok(p_meta_prev, sizeof(p_meta_prev), h->home_dir,
						  "meta.xml.prev")) {
		apply_handoff_set_progress(h, UPDATE_APPLY_ERR_IO, 0, 0,
								   "Install path too long. Nothing changed.");
		goto finish;
	}

	uint8_t expected_dol_sha[CW_SHA256_DIGEST_SIZE];
	if(!cw_hex_decode(h->manifest.dol_sha256, expected_dol_sha,
					  sizeof(expected_dol_sha))) {
		apply_handoff_set_progress(h, UPDATE_APPLY_ERR_HASH, 0, 0,
								   "Manifest SHA-256 invalid. Nothing changed.");
		goto finish;
	}
	uint8_t expected_meta_sha[CW_SHA256_DIGEST_SIZE];
	if(h->manifest.has_meta_xml
	   && !cw_hex_decode(h->manifest.meta_xml_sha256, expected_meta_sha,
						 sizeof(expected_meta_sha))) {
		apply_handoff_set_progress(h, UPDATE_APPLY_ERR_HASH, 0, 0,
								   "Manifest meta.xml hash invalid.");
		goto finish;
	}

	hdr_buf = (char*)malloc(UPDATE_APPLY_HDR_MAX_BYTES + 1u);
	chunk_buf = (uint8_t*)malloc(UPDATE_APPLY_CHUNK_BYTES);
	if(!hdr_buf || !chunk_buf) {
		apply_handoff_set_progress(h, UPDATE_APPLY_ERR_IO, 0, 0,
								   "Out of memory. Nothing changed.");
		goto finish;
	}

	apply_handoff_set_progress(h, UPDATE_APPLY_DOWNLOADING, 0,
							   h->manifest.dol_size,
							   "Connecting to update server...");

	char sock_err[64];
	if(!net_socket_platform_init(sock_err, sizeof(sock_err))) {
		apply_handoff_set_progress(h, UPDATE_APPLY_ERR_NET, 0, 0,
								   "Network unavailable. Nothing changed.");
		goto finish;
	}
	net_inited = true;

	ptime_t total_deadline
		= time_add_ms(time_get(), UPDATE_APPLY_TOTAL_TIMEOUT_MS);

	/* Phase 1: Download boot.dol.tmp and verify streaming SHA-256. */
	uint32_t dol_bytes = 0;
	uint8_t stream_dol_sha[CW_SHA256_DIGEST_SIZE];
	enum apply_dl_res dl = apply_download_file(
		h, &h->dol_url, p_dol_tmp, UPDATE_DOL_MAX_BYTES, h->manifest.dol_size,
		true, hdr_buf, chunk_buf, total_deadline, &dol_bytes, stream_dol_sha);
	if(dl == APPLY_DL_CANCELLED) {
		apply_handoff_set_progress(h, UPDATE_APPLY_CANCELLED, 0, 0,
								   "Update cancelled. Nothing changed.");
		goto finish;
	}
	if(dl == APPLY_DL_ERR_IO) {
		apply_handoff_set_progress(h, UPDATE_APPLY_ERR_IO, 0, 0,
								   "Storage write failed. Nothing changed.");
		goto finish;
	}
	if(dl != APPLY_DL_OK) {
		apply_handoff_set_progress(h, UPDATE_APPLY_ERR_NET, 0, 0,
								   "Download failed or stalled. Nothing changed.");
		goto finish;
	}

	/* Phase 2: Readback-verify DOL binary header + SHA-256 from storage. */
	apply_handoff_set_progress(h, UPDATE_APPLY_VERIFYING, dol_bytes,
							   h->manifest.dol_size,
							   "Verifying download integrity...");

	if(memcmp(stream_dol_sha, expected_dol_sha, CW_SHA256_DIGEST_SIZE) != 0
	   || !apply_readback_verify(h, p_dol_tmp, chunk_buf,
								 UPDATE_APPLY_CHUNK_BYTES,
								 h->manifest.dol_size, true,
								 expected_dol_sha)) {
		(void)remove(p_dol_tmp);
		if(apply_handoff_is_cancelled(h)) {
			apply_handoff_set_progress(h, UPDATE_APPLY_CANCELLED, 0, 0,
									   "Update cancelled. Nothing changed.");
		} else {
			apply_handoff_set_progress(
				h, UPDATE_APPLY_ERR_HASH, dol_bytes, h->manifest.dol_size,
				"DOL verification failed. Nothing changed.");
		}
		goto finish;
	}

	/* Phase 2b: Optional signed meta.xml download & readback verify. */
	if(h->manifest.has_meta_xml) {
		uint32_t meta_bytes = 0;
		uint8_t stream_meta_sha[CW_SHA256_DIGEST_SIZE];
		enum apply_dl_res mdl = apply_download_file(
			h, &h->meta_url, p_meta_tmp, UPDATE_META_XML_MAX_BYTES, 0u, false,
			hdr_buf, chunk_buf, total_deadline, &meta_bytes, stream_meta_sha);
		if(mdl == APPLY_DL_CANCELLED) {
			(void)remove(p_dol_tmp);
			apply_handoff_set_progress(h, UPDATE_APPLY_CANCELLED, 0, 0,
									   "Update cancelled. Nothing changed.");
			goto finish;
		}
		if(mdl != APPLY_DL_OK) {
			(void)remove(p_dol_tmp);
			(void)remove(p_meta_tmp);
			apply_handoff_set_progress(
				h, (mdl == APPLY_DL_ERR_IO) ? UPDATE_APPLY_ERR_IO
											: UPDATE_APPLY_ERR_NET,
				dol_bytes, h->manifest.dol_size,
				"meta.xml download failed. Nothing changed.");
			goto finish;
		}
		if(memcmp(stream_meta_sha, expected_meta_sha, CW_SHA256_DIGEST_SIZE)
			   != 0
		   || !apply_readback_verify(h, p_meta_tmp, chunk_buf,
									 UPDATE_APPLY_CHUNK_BYTES, meta_bytes,
									 false, expected_meta_sha)) {
			(void)remove(p_dol_tmp);
			(void)remove(p_meta_tmp);
			if(apply_handoff_is_cancelled(h)) {
				apply_handoff_set_progress(h, UPDATE_APPLY_CANCELLED, 0, 0,
										   "Update cancelled. Nothing changed.");
			} else {
				apply_handoff_set_progress(
					h, UPDATE_APPLY_ERR_HASH, dol_bytes, h->manifest.dol_size,
					"meta.xml verification failed. Nothing changed.");
			}
			goto finish;
		}
		meta_staged = true;
	}

	/* Phase 3a: HBC-safe backup BEFORE modifying boot.dol!
	 * Copy boot.dol -> boot.dol.bak.tmp (fsynced + size-checked) BEFORE
	 * replacing any existing boot.dol.bak, so boot.dol is never unbacked. */
	if(path_exists(p_dol)) {
		apply_handoff_set_progress(h, UPDATE_APPLY_INSTALLING, dol_bytes,
								   h->manifest.dol_size,
								   "Backing up current boot.dol...");
		if(!apply_copy_file_durable(h, p_dol, p_bak_tmp, chunk_buf,
									UPDATE_APPLY_CHUNK_BYTES)) {
			(void)remove(p_dol_tmp);
			(void)remove(p_meta_tmp);
			if(apply_handoff_is_cancelled(h)) {
				apply_handoff_set_progress(h, UPDATE_APPLY_CANCELLED, 0, 0,
										   "Update cancelled. Nothing changed.");
			} else {
				apply_handoff_set_progress(
					h, UPDATE_APPLY_ERR_IO, 0, 0,
					"Backup failed. Current boot.dol untouched.");
			}
			goto finish;
		}
		/* Last cancel gate BEFORE touching committed boot.dol.bak or boot.dol. */
		thread_mutex_lock(&h->lock);
		if(h->cancelled) {
			thread_mutex_unlock(&h->lock);
			(void)remove(p_bak_tmp);
			(void)remove(p_dol_tmp);
			(void)remove(p_meta_tmp);
			apply_handoff_set_progress(h, UPDATE_APPLY_CANCELLED, 0, 0,
									   "Update cancelled. Nothing changed.");
			goto finish;
		}
		h->installing = true;
		thread_mutex_unlock(&h->lock);

		(void)remove(p_bak);
		if(rename(p_bak_tmp, p_bak) != 0) {
			(void)remove(p_bak_tmp);
			(void)remove(p_dol_tmp);
			(void)remove(p_meta_tmp);
			apply_handoff_set_progress(
				h, UPDATE_APPLY_ERR_IO, 0, 0,
				"Backup rename failed. Current boot.dol untouched.");
			goto finish;
		}
		apply_sync_committed_path(p_bak);
	} else {
		/* Fresh install (no prior boot.dol): gate before final rename. */
		thread_mutex_lock(&h->lock);
		if(h->cancelled) {
			thread_mutex_unlock(&h->lock);
			(void)remove(p_dol_tmp);
			(void)remove(p_meta_tmp);
			apply_handoff_set_progress(h, UPDATE_APPLY_CANCELLED, 0, 0,
									   "Update cancelled. Nothing changed.");
			goto finish;
		}
		h->installing = true;
		thread_mutex_unlock(&h->lock);
	}

	apply_handoff_set_progress(h, UPDATE_APPLY_INSTALLING, dol_bytes,
							   h->manifest.dol_size,
							   "Installing boot.dol...");

	/* Phase 3b: Minimal-window boot.dol swap with automatic rollback! */
	(void)remove(p_dol_prev);
	bool had_existing_dol = path_exists(p_dol);
	if(had_existing_dol && rename(p_dol, p_dol_prev) != 0) {
		(void)remove(p_dol_tmp);
		(void)remove(p_meta_tmp);
		apply_handoff_set_progress(
			h, UPDATE_APPLY_ERR_IO, 0, 0,
			"Could not stage boot.dol. Nothing changed.");
		goto finish;
	}

	int swap_rc = 0;
#if defined(CAVEWII_TESTING)
	if(h->fault == UPDATE_FAULT_SWAP_RENAME
	   || h->fault == UPDATE_FAULT_SWAP_AND_ROLLBACK_RENAME)
		swap_rc = -1;
	else
#endif
		swap_rc = rename(p_dol_tmp, p_dol);

	if(swap_rc != 0) {
		/* Roll back boot.dol.prev -> boot.dol immediately and flush FAT! */
		bool restored = !had_existing_dol;
		if(had_existing_dol) {
			int rb_rc = 0;
#if defined(CAVEWII_TESTING)
			if(h->fault == UPDATE_FAULT_SWAP_AND_ROLLBACK_RENAME)
				rb_rc = -1;
			else
#endif
				rb_rc = rename(p_dol_prev, p_dol);
			if(rb_rc == 0) {
				apply_sync_committed_path(p_dol);
				restored = true;
			}
		}
		(void)remove(p_dol_tmp);
		(void)remove(p_meta_tmp);
		const char* msg = !had_existing_dol
			? "Install swap failed; no boot.dol written."
			: restored ? "Install swap failed; original boot.dol restored."
					   : "Install swap & rollback failed; restore boot.dol.bak.";
		apply_handoff_set_progress(h, UPDATE_APPLY_ERR_IO, 0, 0, msg);
		goto finish;
	}

	apply_sync_committed_path(p_dol);
	if(had_existing_dol)
		(void)remove(p_dol_prev);

	/* Phase 3c: Swap optional meta.xml if staged. */
	if(meta_staged) {
		(void)remove(p_meta_prev);
		bool had_meta = path_exists(p_meta);
		if(!had_meta || rename(p_meta, p_meta_prev) == 0) {
			if(rename(p_meta_tmp, p_meta) == 0) {
				apply_sync_committed_path(p_meta);
				if(had_meta)
					(void)remove(p_meta_prev);
			} else {
				if(had_meta && rename(p_meta_prev, p_meta) == 0)
					apply_sync_committed_path(p_meta);
				(void)remove(p_meta_tmp);
			}
		} else {
			(void)remove(p_meta_tmp);
		}
	}

	{
		char done_msg[96];
		snprintf(done_msg, sizeof(done_msg),
				 "Installed v%s! Restart CavEX to launch.",
				 h->manifest.version);
		apply_handoff_set_progress(h, UPDATE_APPLY_DONE_RESTART, dol_bytes,
								   h->manifest.dol_size, done_msg);
	}

finish:
	if(net_inited)
		net_socket_platform_cleanup();
	free(hdr_buf);
	free(chunk_buf);
#if defined(CAVEWII_TESTING)
	if(h->finish_delay_ms > 0u)
		thread_msleep(h->finish_delay_ms);
#endif

	thread_mutex_lock(&h->lock);
	h->installing = false;
	h->done = true;
	thread_mutex_unlock(&h->lock);
	apply_handoff_unref(h);
	return NULL;
}

static void apply_spawn_worker(void) {
	struct update_apply_handoff* h
		= (struct update_apply_handoff*)calloc(1, sizeof(*h));
	if(!h) {
		s_apply_last.state = UPDATE_APPLY_ERR_IO;
		snprintf(s_apply_last.message, sizeof(s_apply_last.message),
				 "Out of memory.");
		update_apply_publish_progress(&s_apply_last);
		s_apply_phase = APPLY_PHASE_IDLE;
		return;
	}
	if(!thread_mutex_init(&h->lock)) {
		free(h);
		s_apply_last.state = UPDATE_APPLY_ERR_IO;
		snprintf(s_apply_last.message, sizeof(s_apply_last.message),
				 "Worker sync init failed.");
		update_apply_publish_progress(&s_apply_last);
		s_apply_phase = APPLY_PHASE_IDLE;
		return;
	}

	h->refs = 2;
	h->dol_url = s_apply_pending_dol_url;
	h->meta_url = s_apply_pending_meta_url;
	h->manifest = s_apply_pending_manifest;
	snprintf(h->current_version, sizeof(h->current_version), "%s",
			 s_current_version[0] ? s_current_version : "0.0.0");
	snprintf(h->home_dir, sizeof(h->home_dir), "%s", active_home_dir());
	active_pubkey(h->pubkey);
	h->stall_timeout_ms = active_stall_timeout_ms();
#if defined(CAVEWII_TESTING)
	h->fault = s_test_fault;
	h->finish_delay_ms = s_test_finish_delay_ms;
#endif
	h->progress.state = UPDATE_APPLY_DOWNLOADING;
	h->progress.bytes_total = h->manifest.dol_size;
	snprintf(h->progress.message, sizeof(h->progress.message),
			 "Starting download...");

	/* Snapshot initial progress BEFORE spawning worker to avoid data race. */
	struct update_apply_progress init_prog = h->progress;
	memset(&s_apply_worker, 0, sizeof(s_apply_worker));
	if(!thread_spawn_disposable(&s_apply_worker, update_apply_worker, h,
								UPDATE_WORKER_PRIO)) {
		thread_mutex_destroy(&h->lock);
		free(h);
		s_apply_last.state = UPDATE_APPLY_ERR_IO;
		snprintf(s_apply_last.message, sizeof(s_apply_last.message),
				 "Could not start update worker.");
		update_apply_publish_progress(&s_apply_last);
		s_apply_phase = APPLY_PHASE_IDLE;
		return;
	}

	s_apply_handoff = h;
	s_apply_phase = APPLY_PHASE_RUNNING;
	s_apply_last = init_prog;
	update_apply_publish_progress(&s_apply_last);
}

bool update_apply_start_manifest(const struct update_manifest* manifest) {
	if(s_apply_phase != APPLY_PHASE_IDLE || s_apply_handoff != NULL)
		return false;

	memset(&s_apply_last, 0, sizeof(s_apply_last));

	if(!manifest || !manifest->version[0] || !manifest->dol_url[0]
	   || !manifest->dol_sha256[0] || manifest->manual_only
	   || manifest->manual_update_required
	   || manifest->dol_size < UPDATE_DOL_MIN_BYTES
	   || manifest->dol_size > UPDATE_DOL_MAX_BYTES) {
		s_apply_last.state = UPDATE_APPLY_ERR_UNAVAILABLE;
		snprintf(s_apply_last.message, sizeof(s_apply_last.message),
				 "Automatic update unavailable for this release.");
		update_apply_publish_progress(&s_apply_last);
		return false;
	}

	if(!update_apply_is_provisioned()) {
		s_apply_last.state = UPDATE_APPLY_ERR_UNAVAILABLE;
		snprintf(s_apply_last.message, sizeof(s_apply_last.message),
				 "Release signing key not provisioned.");
		update_apply_publish_progress(&s_apply_last);
		return false;
	}

	struct update_url dol_u, meta_u;
	memset(&meta_u, 0, sizeof(meta_u));
	char err[96];
	if(!update_url_parse(manifest->dol_url, &dol_u, err, sizeof(err))) {
		s_apply_last.state = UPDATE_APPLY_ERR_NET;
		snprintf(s_apply_last.message, sizeof(s_apply_last.message),
				 "Invalid .dol URL.");
		update_apply_publish_progress(&s_apply_last);
		return false;
	}
	if(manifest->has_meta_xml
	   && !update_url_parse(manifest->meta_xml_url, &meta_u, err, sizeof(err))) {
		s_apply_last.state = UPDATE_APPLY_ERR_NET;
		snprintf(s_apply_last.message, sizeof(s_apply_last.message),
				 "Invalid meta.xml URL.");
		update_apply_publish_progress(&s_apply_last);
		return false;
	}

	s_apply_pending_manifest = *manifest;
	s_apply_pending_dol_url = dol_u;
	s_apply_pending_meta_url = meta_u;

#ifdef PLATFORM_WII
	net_bringup_request();
	s_apply_phase = APPLY_PHASE_WAIT_BRINGUP;
	s_apply_last.state = UPDATE_APPLY_DOWNLOADING;
	s_apply_last.bytes_total = manifest->dol_size;
	snprintf(s_apply_last.message, sizeof(s_apply_last.message),
			 "Waiting for Wii network...");
	update_apply_publish_progress(&s_apply_last);
#else
	apply_spawn_worker();
#endif
	return true;
}

bool update_apply_start(void) {
	struct update_manifest m;
	if(!update_notice_get_manifest(&m))
		return false;
	return update_apply_start_manifest(&m);
}

void update_apply_cancel(void) {
	if(s_apply_phase == APPLY_PHASE_WAIT_BRINGUP) {
		s_apply_phase = APPLY_PHASE_IDLE;
		memset(&s_apply_last, 0, sizeof(s_apply_last));
		s_apply_last.state = UPDATE_APPLY_CANCELLED;
		snprintf(s_apply_last.message, sizeof(s_apply_last.message),
				 "Update cancelled.");
		update_apply_publish_progress(&s_apply_last);
		return;
	}
	if(s_apply_phase == APPLY_PHASE_RUNNING && s_apply_handoff) {
		thread_mutex_lock(&s_apply_handoff->lock);
		if(!s_apply_handoff->installing)
			s_apply_handoff->cancelled = true;
		thread_mutex_unlock(&s_apply_handoff->lock);
	}
}

static bool apply_state_is_terminal(enum update_apply_state st) {
	switch(st) {
		case UPDATE_APPLY_IDLE:
		case UPDATE_APPLY_DOWNLOADING:
		case UPDATE_APPLY_VERIFYING:
		case UPDATE_APPLY_INSTALLING:
			return false;
		case UPDATE_APPLY_DONE_RESTART:
		case UPDATE_APPLY_CANCELLED:
		case UPDATE_APPLY_ERR_NET:
		case UPDATE_APPLY_ERR_HASH:
		case UPDATE_APPLY_ERR_SIG:
		case UPDATE_APPLY_ERR_IO:
		case UPDATE_APPLY_ERR_UNAVAILABLE:
			return true;
	}
	return true;
}

void update_apply_poll(void) {
#ifdef PLATFORM_WII
	if(s_apply_phase == APPLY_PHASE_WAIT_BRINGUP) {
		enum net_bringup_state st = net_bringup_status(NULL, 0);
		if(st == NET_BRINGUP_READY) {
			apply_spawn_worker();
		} else if(st == NET_BRINGUP_FAILED) {
			s_apply_phase = APPLY_PHASE_IDLE;
			s_apply_last.state = UPDATE_APPLY_ERR_NET;
			snprintf(s_apply_last.message, sizeof(s_apply_last.message),
					 "Wii network unavailable.");
			update_apply_publish_progress(&s_apply_last);
		}
		return;
	}
#endif
	if(s_apply_phase != APPLY_PHASE_RUNNING || !s_apply_handoff)
		return;

	bool done = false;
	struct update_apply_progress snap;
	thread_mutex_lock(&s_apply_handoff->lock);
	done = s_apply_handoff->done;
	snap = s_apply_handoff->progress;
	thread_mutex_unlock(&s_apply_handoff->lock);

	/* Never publish a terminal state (DONE_RESTART / CANCELLED / ERR_*) until
	 * the worker has set done=true and been reaped into APPLY_PHASE_IDLE.
	 * Otherwise Retry/Later/Restart clicks in the UI race with finish: cleanup. */
	if(!done) {
		if(!apply_state_is_terminal(snap.state)) {
			s_apply_last = snap;
			update_apply_publish_progress(&s_apply_last);
		}
		return;
	}

	thread_dispose(&s_apply_worker, true);
	apply_handoff_unref(s_apply_handoff);
	s_apply_handoff = NULL;
	s_apply_phase = APPLY_PHASE_IDLE;

	s_apply_last = snap;
	update_apply_publish_progress(&s_apply_last);
}

enum update_apply_state update_apply_status(struct update_apply_progress* out) {
	if(out)
		*out = s_apply_last;
	return s_apply_last.state;
}

bool update_apply_shutdown(void) {
	bool clean = true;
	if(s_apply_phase == APPLY_PHASE_RUNNING && s_apply_handoff) {
		bool done = false;
		bool installing = false;
		thread_mutex_lock(&s_apply_handoff->lock);
		s_apply_handoff->cancelled = true;
		done = s_apply_handoff->done;
		installing = s_apply_handoff->installing;
		thread_mutex_unlock(&s_apply_handoff->lock);

		if(!done) {
			const uint32_t install_wait_ms = 15000u;
			uint32_t wait_ms
				= installing ? install_wait_ms : UPDATE_NET_SHUTDOWN_WAIT_MS;
			ptime_t deadline = time_add_ms(time_get(), wait_ms);
			while(!done && !time_reached(time_get(), deadline)) {
				thread_msleep(5);
				thread_mutex_lock(&s_apply_handoff->lock);
				done = s_apply_handoff->done;
				if(!installing && s_apply_handoff->installing) {
					installing = true;
					deadline = time_add_ms(time_get(), install_wait_ms);
				}
				thread_mutex_unlock(&s_apply_handoff->lock);
			}
		}

		if(!done)
			clean = false;
		thread_dispose(&s_apply_worker, done);
		apply_handoff_unref(s_apply_handoff);
		s_apply_handoff = NULL;
	}

	memset(&s_apply_worker, 0, sizeof(s_apply_worker));
	memset(&s_apply_pending_manifest, 0, sizeof(s_apply_pending_manifest));
	memset(&s_apply_pending_dol_url, 0, sizeof(s_apply_pending_dol_url));
	memset(&s_apply_pending_meta_url, 0, sizeof(s_apply_pending_meta_url));
	memset(&s_apply_last, 0, sizeof(s_apply_last));
	s_apply_phase = APPLY_PHASE_IDLE;
	update_apply_reset_progress();
	return clean;
}

bool update_apply_is_idle(void) {
	return s_apply_phase == APPLY_PHASE_IDLE && s_apply_handoff == NULL;
}

#if defined(CAVEWII_TESTING)
void update_apply_set_pubkey_for_test(const uint8_t pubkey[32]) {
	if(pubkey) {
		memcpy(s_test_pubkey, pubkey, CW_ED25519_PUBKEY_SIZE);
		s_test_pubkey_set = true;
	} else {
		memset(s_test_pubkey, 0, sizeof(s_test_pubkey));
		s_test_pubkey_set = false;
	}
}

void update_apply_set_home_dir_for_test(const char* dir) {
	if(dir && dir[0])
		snprintf(s_test_home_dir, sizeof(s_test_home_dir), "%s", dir);
	else
		s_test_home_dir[0] = '\0';
}

void update_apply_set_release_seq_for_test(uint64_t seq) {
	s_test_release_seq = seq;
	s_test_release_seq_set = (seq > 0);
}

void update_apply_set_asset_schema_for_test(uint32_t schema) {
	s_test_asset_schema = schema;
	s_test_asset_schema_set = (schema > 0);
}

void update_apply_set_stall_timeout_for_test(uint32_t stall_ms) {
	s_test_stall_timeout_ms = stall_ms;
}

void update_apply_set_fault_for_test(enum update_apply_test_fault fault) {
	s_test_fault = fault;
}

void update_apply_set_finish_delay_ms_for_test(uint32_t delay_ms) {
	s_test_finish_delay_ms = delay_ms;
}
#endif

/* ---- Manifest check lifecycle ------------------------------------------- */

void update_check_net_start(struct config* cfg, const char* current_version) {
	if(s_state != UPDATE_NET_IDLE)
		return;

	update_notice_clear();
	update_apply_register_hooks(update_apply_start, update_apply_cancel,
								update_apply_is_provisioned);

	if(!cfg || !config_read_flag(cfg, "update.check", false)) {
		s_state = UPDATE_NET_DONE;
		return;
	}

	if(current_version && current_version[0]) {
		snprintf(s_current_version, sizeof(s_current_version), "%s",
				 current_version);
	} else {
		snprintf(s_current_version, sizeof(s_current_version), "0.0.0");
	}

	const char* url
		= config_read_string(cfg, "update.url", CW_UPDATE_DEFAULT_URL);
	char err[96];
	if(!update_url_parse(url, &s_pending_url, err, sizeof(err))) {
		fprintf(stderr, "[update] disabled for invalid update.url: %s\n", err);
		s_state = UPDATE_NET_DONE;
		return;
	}

#ifdef PLATFORM_WII
	net_bringup_request();
	s_state = UPDATE_NET_WAIT_BRINGUP;
#else
	update_spawn_worker();
#endif
}

void update_check_net_poll(void) {
	update_apply_poll();

#ifdef PLATFORM_WII
	if(s_state == UPDATE_NET_WAIT_BRINGUP) {
		enum net_bringup_state st = net_bringup_status(NULL, 0);
		if(st == NET_BRINGUP_READY) {
			update_spawn_worker();
		} else if(st == NET_BRINGUP_FAILED) {
			s_state = UPDATE_NET_DONE;
		}
		return;
	}
#endif
	if(s_state != UPDATE_NET_RUNNING || !s_handoff)
		return;

	bool done = false;
	bool ok = false;
	bool has_manifest = false;
	char found_ver[UPDATE_VERSION_STR_MAX];
	found_ver[0] = '\0';
	struct update_manifest found_m;
	memset(&found_m, 0, sizeof(found_m));

	thread_mutex_lock(&s_handoff->lock);
	done = s_handoff->done;
	if(done) {
		ok = s_handoff->ok;
		has_manifest = s_handoff->has_manifest;
		if(ok) {
			snprintf(found_ver, sizeof(found_ver), "%s",
					 s_handoff->found_version);
			if(has_manifest)
				found_m = s_handoff->found_manifest;
		}
	}
	thread_mutex_unlock(&s_handoff->lock);

	if(!done)
		return;

	/* Join completed worker to reclaim its 64 KB MEM2 stack cleanly on Wii. */
	thread_dispose(&s_worker, true);
	update_handoff_unref(s_handoff);
	s_handoff = NULL;
	s_state = UPDATE_NET_DONE;

	if(ok) {
		if(has_manifest)
			update_notice_set_manifest(&found_m);
		else if(update_version_is_newer(s_current_version, found_ver))
			update_notice_set_available(found_ver);
	}
}

bool update_check_net_shutdown(void) {
	bool clean = update_apply_shutdown();
	update_apply_register_hooks(NULL, NULL, NULL);

	if(s_state == UPDATE_NET_RUNNING && s_handoff) {
		bool done = false;
		thread_mutex_lock(&s_handoff->lock);
		s_handoff->abandoned = true;
		done = s_handoff->done;
		thread_mutex_unlock(&s_handoff->lock);

		if(!done) {
			ptime_t deadline
				= time_add_ms(time_get(), UPDATE_NET_SHUTDOWN_WAIT_MS);
			while(!done && !time_reached(time_get(), deadline)) {
				thread_msleep(5);
				thread_mutex_lock(&s_handoff->lock);
				done = s_handoff->done;
				thread_mutex_unlock(&s_handoff->lock);
			}
		}

		if(!done)
			clean = false;
		thread_dispose(&s_worker, done);
		update_handoff_unref(s_handoff);
		s_handoff = NULL;
	}

	memset(&s_worker, 0, sizeof(s_worker));
	memset(&s_pending_url, 0, sizeof(s_pending_url));
#if CW_TEST_PROFILES
	update_check_net_clear_rig_pubkey();
#endif
	s_current_version[0] = '\0';
	s_state = UPDATE_NET_IDLE;
	update_notice_clear();
	return clean;
}

bool update_check_net_is_idle(void) {
	return (s_state == UPDATE_NET_IDLE || s_state == UPDATE_NET_DONE)
		&& s_handoff == NULL;
}
