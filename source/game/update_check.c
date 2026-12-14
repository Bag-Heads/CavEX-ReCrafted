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

#include "update_check.h"

#include "../config.h" /* brings in parson/parson.h within source/game/ stratum */

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool s_notice_available;
static bool s_notice_has_manifest;
static char s_notice_version[UPDATE_VERSION_STR_MAX];
static struct update_manifest s_notice_manifest;
static struct update_apply_progress s_apply_progress;
static update_apply_start_hook_fn s_apply_start_hook;
static update_apply_cancel_hook_fn s_apply_cancel_hook;
static update_apply_available_hook_fn s_apply_avail_hook;

static bool is_ascii_space(char c) {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool is_ascii_digit(char c) {
	return c >= '0' && c <= '9';
}

static bool is_semver_ident_char(char c) {
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
		|| (c >= 'A' && c <= 'Z') || c == '.' || c == '-';
}

static char ascii_tolower(char c) {
	if(c >= 'A' && c <= 'Z')
		return (char)(c - 'A' + 'a');
	return c;
}

static bool ascii_prefix_ci(const char* s, size_t len, const char* prefix) {
	size_t plen = strlen(prefix);
	if(len < plen)
		return false;
	for(size_t i = 0; i < plen; i++) {
		if(ascii_tolower(s[i]) != ascii_tolower(prefix[i]))
			return false;
	}
	return true;
}

/* ---- Legacy 3-part SemVer (M2) ------------------------------------------ */

static bool parse_ucomp(const char** pp, int* out_val) {
	const char* p = *pp;
	if(!is_ascii_digit(*p))
		return false;
	int val = 0;
	while(is_ascii_digit(*p)) {
		int d = *p - '0';
		if(val > (INT_MAX - d) / 10)
			return false;
		val = val * 10 + d;
		p++;
	}
	*pp = p;
	*out_val = val;
	return true;
}

static bool parse_version_span(const char* text, struct update_version* out,
							   const char** out_norm_start,
							   size_t* out_norm_len) {
	if(!text || !out)
		return false;

	const char* p = text;
	while(*p && is_ascii_space(*p))
		p++;

	if(*p == 'v' || *p == 'V')
		p++;

	const char* norm_start = p;
	int major = 0, minor = 0, patch = 0;
	if(!parse_ucomp(&p, &major))
		return false;
	if(*p != '.')
		return false;
	p++;
	if(!parse_ucomp(&p, &minor))
		return false;
	if(*p != '.')
		return false;
	p++;
	if(!parse_ucomp(&p, &patch))
		return false;

	bool prerelease = false;
	if(*p == '-') {
		p++;
		size_t pre_len = 0;
		while(*p && is_semver_ident_char(*p)) {
			pre_len++;
			p++;
		}
		if(pre_len == 0)
			return false;
		prerelease = true;
	}

	if(*p == '+') {
		p++;
		size_t build_len = 0;
		while(*p && is_semver_ident_char(*p)) {
			build_len++;
			p++;
		}
		if(build_len == 0)
			return false;
	}

	const char* norm_end = p;
	while(*p && is_ascii_space(*p))
		p++;
	if(*p != '\0')
		return false;

	out->major = major;
	out->minor = minor;
	out->patch = patch;
	out->prerelease = prerelease;
	if(out_norm_start)
		*out_norm_start = norm_start;
	if(out_norm_len)
		*out_norm_len = (size_t)(norm_end - norm_start);
	return true;
}

bool update_version_parse(const char* text, struct update_version* out) {
	return parse_version_span(text, out, NULL, NULL);
}

static bool copy_normalized_version(const char* raw_ver, char* out,
									size_t out_cap) {
	if(!raw_ver || !out || out_cap == 0)
		return false;
	struct update_version parsed;
	const char* norm_start = NULL;
	size_t norm_len = 0;
	if(!parse_version_span(raw_ver, &parsed, &norm_start, &norm_len))
		return false;
	if(norm_len == 0 || norm_len >= out_cap)
		return false;
	memcpy(out, norm_start, norm_len);
	out[norm_len] = '\0';
	return true;
}

int update_version_compare(struct update_version a, struct update_version b) {
	if(a.major != b.major)
		return a.major < b.major ? -1 : 1;
	if(a.minor != b.minor)
		return a.minor < b.minor ? -1 : 1;
	if(a.patch != b.patch)
		return a.patch < b.patch ? -1 : 1;
	if(a.prerelease != b.prerelease)
		return a.prerelease ? -1 : 1;
	return 0;
}

bool update_version_is_newer(const char* current, const char* candidate) {
	struct update_version cur, cand;
	if(!update_version_parse(current, &cur))
		return false;
	if(!update_version_parse(candidate, &cand))
		return false;
	if(cand.prerelease)
		return false;
	return update_version_compare(cand, cur) > 0;
}

/* ---- 3-or-4-part SemVer (0.1.2 and 0.1.2.1 hotfixes) -------------------- */

static bool parse_u32_comp(const char** pp, uint32_t* out_val) {
	const char* p = *pp;
	if(!is_ascii_digit(*p))
		return false;
	/* Reject multi-digit leading zeros (e.g. "01") per SemVer 2.0.0. */
	if(*p == '0' && is_ascii_digit(p[1]))
		return false;
	uint32_t val = 0;
	while(is_ascii_digit(*p)) {
		uint32_t d = (uint32_t)(*p - '0');
		if(val > (UINT32_MAX - d) / 10u)
			return false;
		val = val * 10u + d;
		p++;
	}
	*pp = p;
	*out_val = val;
	return true;
}

static bool parse_semver_span(const char* text, struct update_semver* out,
							  const char** out_norm_start,
							  size_t* out_norm_len) {
	if(!text || !out)
		return false;

	const char* p = text;
	while(*p && is_ascii_space(*p))
		p++;

	if(*p == 'v' || *p == 'V')
		p++;

	const char* norm_start = p;
	uint32_t major = 0, minor = 0, patch = 0, hotfix = 0;
	if(!parse_u32_comp(&p, &major))
		return false;
	if(*p != '.')
		return false;
	p++;
	if(!parse_u32_comp(&p, &minor))
		return false;
	if(*p != '.')
		return false;
	p++;
	if(!parse_u32_comp(&p, &patch))
		return false;

	/* Optional 4th numeric hotfix component (e.g. "0.1.2.1"). */
	if(*p == '.') {
		p++;
		if(!parse_u32_comp(&p, &hotfix))
			return false;
	}

	bool prerelease = false;
	if(*p == '-') {
		p++;
		size_t pre_len = 0;
		while(*p && is_semver_ident_char(*p)) {
			pre_len++;
			p++;
		}
		if(pre_len == 0)
			return false;
		prerelease = true;
	}

	if(*p == '+') {
		p++;
		size_t build_len = 0;
		while(*p && is_semver_ident_char(*p)) {
			build_len++;
			p++;
		}
		if(build_len == 0)
			return false;
	}

	const char* norm_end = p;
	while(*p && is_ascii_space(*p))
		p++;
	if(*p != '\0')
		return false;

	out->major = major;
	out->minor = minor;
	out->patch = patch;
	out->hotfix = hotfix;
	out->prerelease = prerelease;
	if(out_norm_start)
		*out_norm_start = norm_start;
	if(out_norm_len)
		*out_norm_len = (size_t)(norm_end - norm_start);
	return true;
}

bool update_semver_parse(const char* text, struct update_semver* out) {
	return parse_semver_span(text, out, NULL, NULL);
}

static bool copy_normalized_semver(const char* raw_ver, char* out,
								   size_t out_cap, struct update_semver* parsed) {
	if(!raw_ver || !out || out_cap == 0)
		return false;
	struct update_semver tmp;
	const char* norm_start = NULL;
	size_t norm_len = 0;
	if(!parse_semver_span(raw_ver, &tmp, &norm_start, &norm_len))
		return false;
	if(norm_len == 0 || norm_len >= out_cap)
		return false;
	memcpy(out, norm_start, norm_len);
	out[norm_len] = '\0';
	if(parsed)
		*parsed = tmp;
	return true;
}

int update_semver_compare(struct update_semver a, struct update_semver b) {
	if(a.major != b.major)
		return a.major < b.major ? -1 : 1;
	if(a.minor != b.minor)
		return a.minor < b.minor ? -1 : 1;
	if(a.patch != b.patch)
		return a.patch < b.patch ? -1 : 1;
	if(a.hotfix != b.hotfix)
		return a.hotfix < b.hotfix ? -1 : 1;
	if(a.prerelease != b.prerelease)
		return a.prerelease ? -1 : 1;
	return 0;
}

bool update_semver_is_newer(const char* current, const char* candidate) {
	struct update_semver cur, cand;
	if(!update_semver_parse(current, &cur))
		return false;
	if(!update_semver_parse(candidate, &cand))
		return false;
	if(cand.prerelease)
		return false;
	return update_semver_compare(cand, cur) > 0;
}

/* ---- URL & HTTP helpers ------------------------------------------------- */

static void set_url_err(char* err, size_t err_cap, const char* msg) {
	if(err && err_cap > 0)
		snprintf(err, err_cap, "%s", msg ? msg : "invalid URL");
}

bool update_url_parse(const char* url, struct update_url* out, char* err,
					  size_t err_cap) {
	if(err && err_cap > 0)
		err[0] = '\0';
	if(!url || !out) {
		set_url_err(err, err_cap, "invalid arguments");
		return false;
	}
	memset(out, 0, sizeof(*out));

	size_t url_len = strlen(url);
	if(url_len == 0) {
		set_url_err(err, err_cap, "empty URL");
		return false;
	}

	/* Guard against CRLF / header injection, whitespace, control & non-ASCII. */
	for(size_t i = 0; i < url_len; i++) {
		unsigned char c = (unsigned char)url[i];
		if(c <= 0x20u || c >= 0x7Fu) {
			set_url_err(err, err_cap,
						"URL contains whitespace, control, or non-ASCII characters");
			return false;
		}
	}

	if(ascii_prefix_ci(url, url_len, "https://")) {
		set_url_err(err, err_cap,
					"HTTPS not supported; use a plain-HTTP mirror URL");
		return false;
	}
	if(!ascii_prefix_ci(url, url_len, "http://")) {
		set_url_err(err, err_cap, "URL must start with http://");
		return false;
	}

	const char* auth = url + 7;
	const char* p = auth;
	while(*p && *p != '/' && *p != '?' && *p != '#')
		p++;
	size_t auth_len = (size_t)(p - auth);
	if(auth_len == 0) {
		set_url_err(err, err_cap, "empty host");
		return false;
	}

	if(memchr(auth, '@', auth_len) != NULL) {
		set_url_err(err, err_cap, "userinfo in URL not supported");
		return false;
	}

	const char* colon = (const char*)memchr(auth, ':', auth_len);
	size_t host_len = colon ? (size_t)(colon - auth) : auth_len;
	if(host_len == 0) {
		set_url_err(err, err_cap, "empty host");
		return false;
	}
	if(host_len >= sizeof(out->host)) {
		set_url_err(err, err_cap, "host too long");
		return false;
	}
	for(size_t i = 0; i < host_len; i++) {
		if(auth[i] == '\\' || auth[i] == '[' || auth[i] == ']') {
			set_url_err(err, err_cap, "invalid host character");
			return false;
		}
	}

	uint16_t port = 80;
	if(colon) {
		const char* port_p = colon + 1;
		size_t port_len = (size_t)((auth + auth_len) - port_p);
		if(port_len == 0) {
			set_url_err(err, err_cap, "invalid port");
			return false;
		}
		unsigned long port_val = 0;
		for(size_t i = 0; i < port_len; i++) {
			if(!is_ascii_digit(port_p[i])) {
				set_url_err(err, err_cap, "invalid port");
				return false;
			}
			port_val = port_val * 10u + (unsigned long)(port_p[i] - '0');
			if(port_val > 65535u) {
				set_url_err(err, err_cap, "invalid port");
				return false;
			}
		}
		if(port_val == 0) {
			set_url_err(err, err_cap, "invalid port");
			return false;
		}
		port = (uint16_t)port_val;
	}

	memcpy(out->host, auth, host_len);
	out->host[host_len] = '\0';
	out->port = port;

	/* Path ends before any URL fragment '#'. */
	const char* path_end = p;
	while(*path_end && *path_end != '#')
		path_end++;
	size_t path_len = (size_t)(path_end - p);
	if(path_len == 0) {
		out->path[0] = '/';
		out->path[1] = '\0';
	} else if(*p == '?') {
		if(path_len + 1 >= sizeof(out->path)) {
			set_url_err(err, err_cap, "path too long");
			return false;
		}
		out->path[0] = '/';
		memcpy(out->path + 1, p, path_len);
		out->path[path_len + 1] = '\0';
	} else {
		if(path_len >= sizeof(out->path)) {
			set_url_err(err, err_cap, "path too long");
			return false;
		}
		memcpy(out->path, p, path_len);
		out->path[path_len] = '\0';
	}

	return true;
}

int update_http_build_request(const struct update_url* u,
							  const char* current_version, char* out,
							  size_t cap) {
	if(!out || cap == 0)
		return -1;
	out[0] = '\0';
	if(!u || !u->host[0] || u->port == 0 || u->path[0] != '/')
		return -1;

	char safe_ver[UPDATE_VERSION_STR_MAX];
	size_t vlen = 0;
	if(current_version) {
		for(const char* p = current_version;
			*p && vlen + 1 < sizeof(safe_ver); p++) {
			unsigned char c = (unsigned char)*p;
			if(c <= 0x20u || c >= 0x7Fu)
				break;
			safe_ver[vlen++] = *p;
		}
	}
	if(vlen == 0) {
		snprintf(safe_ver, sizeof(safe_ver), "0.0.0");
	} else {
		safe_ver[vlen] = '\0';
	}

	int n;
	if(u->port == 80) {
		n = snprintf(
			out, cap,
			"GET %s HTTP/1.0\r\n"
			"Host: %s\r\n"
			"User-Agent: CavEX/%s\r\n"
			"Accept: application/json, text/plain\r\n"
			"Connection: close\r\n"
			"\r\n",
			u->path, u->host, safe_ver);
	} else {
		n = snprintf(
			out, cap,
			"GET %s HTTP/1.0\r\n"
			"Host: %s:%u\r\n"
			"User-Agent: CavEX/%s\r\n"
			"Accept: application/json, text/plain\r\n"
			"Connection: close\r\n"
			"\r\n",
			u->path, u->host, (unsigned)u->port, safe_ver);
	}

	if(n < 0 || (size_t)n >= cap) {
		out[0] = '\0';
		return -1;
	}
	return n;
}

static bool find_header_end(const char* raw, size_t raw_len,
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

static bool status_line_is_200(const char* line, size_t len) {
	/* Require HTTP/1.0 or HTTP/1.1 followed by spaces and exact code 200. */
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

static bool header_value_contains_ci(const char* s, size_t len,
									 const char* needle) {
	size_t nlen = strlen(needle);
	if(nlen == 0 || len < nlen)
		return false;
	for(size_t i = 0; i + nlen <= len; i++) {
		if(ascii_prefix_ci(s + i, len - i, needle))
			return true;
	}
	return false;
}

static bool headers_are_chunked(const char* hdr, size_t hdr_len) {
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

		if(first_line) {
			first_line = false;
			continue;
		}
		size_t line_len = line_end - line_start;
		if(ascii_prefix_ci(hdr + line_start, line_len, "Transfer-Encoding:")) {
			const char* val = hdr + line_start + 18;
			size_t val_len = line_len - 18;
			if(header_value_contains_ci(val, val_len, "chunked"))
				return true;
		}
	}
	return false;
}

static int hex_digit_val(char c) {
	if(c >= '0' && c <= '9')
		return c - '0';
	if(c >= 'a' && c <= 'f')
		return 10 + (c - 'a');
	if(c >= 'A' && c <= 'F')
		return 10 + (c - 'A');
	return -1;
}

/* Decode RFC 7230 chunked transfer encoding into dst[0..dst_cap] (caller
 * allocates at least dst_cap + 1 bytes for trailing NUL). Sets *out_too_large
 * when a well-formed chunk would exceed dst_cap. */
static bool decode_chunked_body(const char* src, size_t src_len, char* dst,
								size_t dst_cap, size_t* out_len,
								bool* out_too_large) {
	if(out_too_large)
		*out_too_large = false;
	size_t pos = 0;
	size_t out = 0;
	bool saw_zero = false;

	while(pos < src_len) {
		size_t chunk_size = 0;
		size_t digits = 0;
		while(pos < src_len) {
			int hv = hex_digit_val(src[pos]);
			if(hv < 0)
				break;
			if((size_t)hv > dst_cap
			   || chunk_size > (dst_cap - (size_t)hv) / 16u) {
				if(out_too_large)
					*out_too_large = true;
				return false;
			}
			chunk_size = chunk_size * 16u + (size_t)hv;
			digits++;
			pos++;
		}
		if(digits == 0)
			return false;

		/* After chunk-size hex digits, only ';', OWS, or EOL is legal. */
		if(pos < src_len && src[pos] != ';' && src[pos] != ' '
		   && src[pos] != '\t' && src[pos] != '\r' && src[pos] != '\n')
			return false;

		/* Skip optional chunk extensions until EOL. */
		while(pos < src_len && src[pos] != '\r' && src[pos] != '\n')
			pos++;
		if(pos >= src_len)
			return false;
		if(src[pos] == '\r') {
			pos++;
			if(pos >= src_len || src[pos] != '\n')
				return false;
		}
		pos++; /* consume '\n' */

		if(chunk_size == 0) {
			saw_zero = true;
			break;
		}

		if(chunk_size > dst_cap - out) {
			if(out_too_large)
				*out_too_large = true;
			return false;
		}
		if(chunk_size > src_len - pos)
			return false;
		memcpy(dst + out, src + pos, chunk_size);
		out += chunk_size;
		pos += chunk_size;

		/* Require CRLF or LF terminating the chunk payload. */
		if(pos >= src_len)
			return false;
		if(src[pos] == '\r') {
			pos++;
			if(pos >= src_len || src[pos] != '\n')
				return false;
		} else if(src[pos] != '\n') {
			return false;
		}
		pos++; /* consume '\n' */
	}

	if(!saw_zero)
		return false;
	dst[out] = '\0';
	*out_len = out;
	return true;
}

static bool decode_http_200_body(const char* raw, size_t raw_len,
								 size_t max_raw, size_t max_body,
								 char** out_body, size_t* out_body_len,
								 bool* out_too_large) {
	if(out_too_large)
		*out_too_large = false;
	if(!raw || raw_len == 0 || !out_body || !out_body_len)
		return false;
	if(raw_len > max_raw) {
		if(out_too_large)
			*out_too_large = true;
		return false;
	}

	size_t hdr_len = 0, body_off = 0;
	if(!find_header_end(raw, raw_len, &hdr_len, &body_off))
		return false;

	size_t status_end = 0;
	while(status_end < hdr_len && raw[status_end] != '\r'
		  && raw[status_end] != '\n')
		status_end++;
	if(!status_line_is_200(raw, status_end))
		return false;

	const char* body = raw + body_off;
	size_t body_len = raw_len - body_off;
	if(body_len == 0)
		return false;

	bool chunked = headers_are_chunked(raw, hdr_len);
	if(!chunked && body_len > max_body) {
		if(out_too_large)
			*out_too_large = true;
		return false;
	}

	char* decoded = (char*)malloc(max_body + 1u);
	if(!decoded)
		return false;

	size_t decoded_len = 0;
	bool body_ok = false;
	if(chunked) {
		body_ok = decode_chunked_body(body, body_len, decoded, max_body,
									  &decoded_len, out_too_large);
	} else {
		memcpy(decoded, body, body_len);
		decoded[body_len] = '\0';
		decoded_len = body_len;
		body_ok = true;
	}

	if(!body_ok || decoded_len == 0) {
		free(decoded);
		return false;
	}

	*out_body = decoded;
	*out_body_len = decoded_len;
	return true;
}

/* Internal scanner distinguishing depth overflow from syntax/mismatch/trailing
 * garbage. When require_single_object is true, enforces a single root `{...}`
 * with only JSON ASCII whitespace before '{' and after its matching '}'. */
enum json_scan_res {
	JSON_SCAN_OK = 0,
	JSON_SCAN_DEPTH_EXCEEDED,
	JSON_SCAN_SYNTAX_ERR,
};

static enum json_scan_res scan_json_structure(const char* json, size_t json_len,
											  uint32_t max_depth,
											  bool require_single_object) {
	if(!json || json_len == 0 || max_depth == 0)
		return JSON_SCAN_SYNTAX_ERR;

	char stack[64];
	uint32_t depth = 0;
	bool in_string = false;
	bool escaped = false;
	bool started_root = false;
	bool closed_root = false;

	for(size_t i = 0; i < json_len; i++) {
		char c = json[i];
		if(in_string) {
			if(escaped) {
				escaped = false;
			} else if(c == '\\') {
				escaped = true;
			} else if(c == '"') {
				in_string = false;
			}
			continue;
		}

		if(require_single_object) {
			if(!started_root) {
				if(is_ascii_space(c))
					continue;
				if(c != '{')
					return JSON_SCAN_SYNTAX_ERR;
				started_root = true;
			} else if(closed_root) {
				if(is_ascii_space(c))
					continue;
				return JSON_SCAN_SYNTAX_ERR; /* trailing garbage or 2nd root */
			}
		}

		if(c == '"') {
			in_string = true;
		} else if(c == '{' || c == '[') {
			if(depth >= max_depth)
				return JSON_SCAN_DEPTH_EXCEEDED;
			if(depth < sizeof(stack))
				stack[depth] = c;
			depth++;
		} else if(c == '}' || c == ']') {
			if(depth == 0)
				return JSON_SCAN_SYNTAX_ERR;
			depth--;
			if(depth < sizeof(stack)) {
				char expected = (c == '}') ? '{' : '[';
				if(stack[depth] != expected)
					return JSON_SCAN_SYNTAX_ERR;
			}
			if(require_single_object && depth == 0)
				closed_root = true;
		}
	}

	if(in_string || depth != 0)
		return JSON_SCAN_SYNTAX_ERR;
	if(require_single_object && (!started_root || !closed_root))
		return JSON_SCAN_SYNTAX_ERR;
	return JSON_SCAN_OK;
}

bool update_json_depth_within(const char* json, size_t json_len,
							  uint32_t max_depth) {
	return scan_json_structure(json, json_len, max_depth, false)
		== JSON_SCAN_OK;
}

/* Extract a JSON string value strictly rejecting decoded embedded NUL bytes
 * (such as "\u0000" decoded by parson's UTF-16 unescaper). */
static bool json_value_get_strict_cstr(const JSON_Value* v,
									   const char** out_str, size_t* out_len) {
	if(!v || json_value_get_type(v) != JSONString)
		return false;
	const char* s = json_value_get_string(v);
	size_t len = json_value_get_string_len(v);
	if(!s || memchr(s, '\0', len) != NULL)
		return false;
	if(out_str)
		*out_str = s;
	if(out_len)
		*out_len = len;
	return true;
}

static bool json_object_get_strict_cstr(const JSON_Object* obj,
										const char* name, const char** out_str,
										size_t* out_len) {
	return json_value_get_strict_cstr(json_object_get_value(obj, name), out_str,
									  out_len);
}

bool update_http_parse_response(const char* raw, size_t raw_len,
								char* out_version, size_t out_cap) {
	if(!out_version || out_cap == 0)
		return false;
	out_version[0] = '\0';

	char* decoded = NULL;
	size_t decoded_len = 0;
	if(!decode_http_200_body(raw, raw_len, UPDATE_HTTP_MAX_RESPONSE_BYTES,
							 UPDATE_HTTP_MAX_RESPONSE_BYTES, &decoded,
							 &decoded_len, NULL))
		return false;

	if(memchr(decoded, '\0', decoded_len) != NULL) {
		free(decoded);
		return false;
	}

	/* Trim leading/trailing whitespace on the decoded body. */
	size_t start = 0;
	while(start < decoded_len && is_ascii_space(decoded[start]))
		start++;
	size_t end = decoded_len;
	while(end > start && is_ascii_space(decoded[end - 1]))
		end--;
	if(start >= end) {
		free(decoded);
		return false;
	}
	decoded[end] = '\0';
	const char* trimmed = decoded + start;
	size_t trimmed_len = end - start;

	bool ok = false;
	if(trimmed[0] == '{') {
		if(scan_json_structure(trimmed, trimmed_len,
							   UPDATE_MANIFEST_MAX_JSON_DEPTH, true)
		   == JSON_SCAN_OK) {
			JSON_Value* root = json_parse_string(trimmed);
			if(root && json_value_get_type(root) == JSONObject) {
				JSON_Object* obj = json_value_get_object(root);
				const char* ver = NULL;
				if(!json_object_get_strict_cstr(obj, "tag_name", &ver, NULL)) {
					if(!json_object_get_strict_cstr(obj, "version", &ver,
													NULL)) {
						JSON_Value* mv
							= json_object_dotget_value(obj, "meta.version");
						(void)json_value_get_strict_cstr(mv, &ver, NULL);
					}
				}
				if(ver)
					ok = copy_normalized_version(ver, out_version, out_cap);
			}
			if(root)
				json_value_free(root);
		}
	} else {
		ok = copy_normalized_version(trimmed, out_version, out_cap);
	}

	free(decoded);
	if(!ok)
		out_version[0] = '\0';
	return ok;
}

/* ---- Signed canonical manifest envelope (verify-before-parse) ----------- */

/* Sanitize a changelog bullet into strictly printable ASCII (0x20..0x7E) so
 * control chars, Beta colour-code prefix 0xA7, and UTF-8 mojibake can never
 * reach the single-byte font renderer. Always leaves dst NUL-terminated
 * (empty string on false). */
static bool copy_summary_bullet(const char* src, size_t src_len, char* dst,
								size_t dst_cap) {
	if(!dst || dst_cap == 0)
		return false;
	dst[0] = '\0';
	if(!src || dst_cap < 2)
		return false;

	size_t out = 0;
	for(size_t i = 0; i < src_len && out + 1 < dst_cap; i++) {
		unsigned char c = (unsigned char)src[i];
		if(c == '\t')
			c = ' ';
		if(c < 0x20u || c >= 0x7Fu)
			continue;
		if(out == 0 && c == ' ')
			continue; /* strip leading spaces even after control chars */
		dst[out++] = (char)c;
	}
	while(out > 0 && dst[out - 1] == ' ')
		out--;
	dst[out] = '\0';

	/* Strip optional leading "- " or "* " bullet prefix and re-trim. */
	if(out >= 2 && (dst[0] == '-' || dst[0] == '*') && dst[1] == ' ') {
		size_t skip = 2;
		while(skip < out && dst[skip] == ' ')
			skip++;
		out -= skip;
		memmove(dst, dst + skip, out);
		dst[out] = '\0';
	}

	if(out == 0) {
		dst[0] = '\0';
		return false;
	}
	return true;
}

static bool copy_exact_hex_lower(const char* src, size_t expected_len,
								 char* dst, size_t dst_cap) {
	if(!src || !dst || dst_cap <= expected_len)
		return false;
	size_t i = 0;
	while(src[i] && i < expected_len) {
		if(hex_digit_val(src[i]) < 0)
			return false;
		dst[i] = ascii_tolower(src[i]);
		i++;
	}
	if(i != expected_len || src[i] != '\0')
		return false;
	dst[expected_len] = '\0';
	return true;
}

/* Extract an exact integer in [min_val, max_val] from a JSON object field.
 * Bounds max_val <= 2^53 - 1 so IEEE-754 double represents every integer
 * exactly without needing math.h (NaN/Inf/negative all fail the range check). */
static bool json_get_exact_u64(const JSON_Object* obj, const char* name,
							   uint64_t min_val, uint64_t max_val,
							   uint64_t* out_val) {
	JSON_Value* v = json_object_get_value(obj, name);
	if(!v || json_value_get_type(v) != JSONNumber)
		return false;
	double d = json_value_get_number(v);
	/* NaN, +/-Inf, negative, and > 2^53-1 all fail !(d >= 0.0 && d <= max). */
	if(!(d >= 0.0 && d <= 9007199254740991.0))
		return false;
	uint64_t u = (uint64_t)d;
	if((double)u != d)
		return false;
	if(u < min_val || u > max_val)
		return false;
	*out_val = u;
	return true;
}

enum update_manifest_err update_manifest_verify_and_parse(
	const char* raw, size_t raw_len,
	const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE], const char* current_version,
	uint64_t current_release_seq, uint32_t current_asset_schema,
	struct update_manifest* out) {
	if(!out)
		return UPDATE_MANIFEST_ERR_ARGS;
	memset(out, 0, sizeof(*out));

	if(!raw || !current_version)
		return UPDATE_MANIFEST_ERR_ARGS;

	struct update_semver cur_ver;
	if(!update_semver_parse(current_version, &cur_ver))
		return UPDATE_MANIFEST_ERR_ARGS;

	if(raw_len > UPDATE_MANIFEST_MAX_BYTES)
		return UPDATE_MANIFEST_ERR_TOO_LARGE;

	if(cw_ed25519_pubkey_is_zero(pubkey))
		return UPDATE_MANIFEST_ERR_KEY_UNPROVISIONED;

	/* 1. Strictly parse canonical envelope header BEFORE touching JSON:
	 *      "CWUPD1 " (7) + <128 hex chars> + "\n" (1) = 136 bytes. */
	if(raw_len < UPDATE_MANIFEST_HEADER_LEN + 2u)
		return UPDATE_MANIFEST_ERR_ENVELOPE;
	if(memcmp(raw, UPDATE_MANIFEST_HEADER_PREFIX, 7u) != 0)
		return UPDATE_MANIFEST_ERR_ENVELOPE;
	if(raw[UPDATE_MANIFEST_HEADER_LEN - 1u] != '\n')
		return UPDATE_MANIFEST_ERR_ENVELOPE;

	char sig_hex[UPDATE_SIG_HEX_LEN + 1u];
	memcpy(sig_hex, raw + 7u, UPDATE_SIG_HEX_LEN);
	sig_hex[UPDATE_SIG_HEX_LEN] = '\0';

	uint8_t sig[CW_ED25519_SIG_SIZE];
	if(!cw_hex_decode(sig_hex, sig, sizeof(sig)))
		return UPDATE_MANIFEST_ERR_ENVELOPE;

	const char* json_bytes = raw + UPDATE_MANIFEST_HEADER_LEN;
	size_t json_len = raw_len - UPDATE_MANIFEST_HEADER_LEN;

	/* 2. Verify Ed25519 signature over ("cavex-upd-v1\0" || raw_json_bytes)
	 *    BEFORE any JSON scanning or parsing! */
	if(!cw_ed25519_verify_prefixed(
		   sig, (const uint8_t*)UPDATE_MANIFEST_DOMAIN_PREFIX,
		   UPDATE_MANIFEST_DOMAIN_LEN, (const uint8_t*)json_bytes, json_len,
		   pubkey)) {
		return UPDATE_MANIFEST_ERR_SIGNATURE;
	}

	/* 3. Reject embedded raw NUL bytes before handing to C-string parser. */
	if(memchr(json_bytes, '\0', json_len) != NULL)
		return UPDATE_MANIFEST_ERR_JSON_SCHEMA;

	/* 4. Non-recursive single-root-object & depth-16 guard (safe on Wii's
	 *    64 KB stack; rejects >16 depth, mismatched brackets, UTF-8 BOM, and
	 *    trailing garbage / second JSON object). */
	enum json_scan_res scan = scan_json_structure(
		json_bytes, json_len, UPDATE_MANIFEST_MAX_JSON_DEPTH, true);
	if(scan == JSON_SCAN_DEPTH_EXCEEDED)
		return UPDATE_MANIFEST_ERR_JSON_DEPTH;
	if(scan != JSON_SCAN_OK)
		return UPDATE_MANIFEST_ERR_JSON_SCHEMA;

	/* 5. Heap-copy the bounded JSON payload + NUL and parse strictly. */
	char* json_buf = (char*)malloc(json_len + 1u);
	if(!json_buf)
		return UPDATE_MANIFEST_ERR_JSON_SCHEMA;
	memcpy(json_buf, json_bytes, json_len);
	json_buf[json_len] = '\0';

	JSON_Value* root = json_parse_string(json_buf);
	free(json_buf);
	if(!root || json_value_get_type(root) != JSONObject) {
		if(root)
			json_value_free(root);
		return UPDATE_MANIFEST_ERR_JSON_SCHEMA;
	}

	JSON_Object* obj = json_value_get_object(root);
	struct update_manifest m;
	memset(&m, 0, sizeof(m));

	enum update_manifest_err err = UPDATE_MANIFEST_ERR_JSON_SCHEMA;
	uint64_t schema_v = 0, seq_v = 0, dol_sz = 0;

	if(!json_get_exact_u64(obj, "schema_version", 1u, 1u, &schema_v))
		goto fail;
	m.schema_version = (uint32_t)schema_v;

	if(!json_get_exact_u64(obj, "release_seq", 1u,
						   UINT64_C(9007199254740991), &seq_v))
		goto fail;
	m.release_seq = seq_v;

	const char* ver_str = NULL;
	struct update_semver cand_ver;
	if(!json_object_get_strict_cstr(obj, "version", &ver_str, NULL)
	   || !copy_normalized_semver(ver_str, m.version, sizeof(m.version),
								  &cand_ver))
		goto fail;

	/* changelog: required JSON array of NUL-free strings (all signed). */
	JSON_Value* cl_val = json_object_get_value(obj, "changelog");
	if(!cl_val || json_value_get_type(cl_val) != JSONArray)
		goto fail;
	JSON_Array* cl_arr = json_value_get_array(cl_val);
	size_t cl_count = json_array_get_count(cl_arr);
	for(size_t i = 0; i < cl_count; i++) {
		JSON_Value* elem = json_array_get_value(cl_arr, i);
		const char* line = NULL;
		size_t line_len = 0;
		if(!json_value_get_strict_cstr(elem, &line, &line_len))
			goto fail;
		if(m.changelog_count < UPDATE_MAX_SUMMARY_LINES) {
			if(copy_summary_bullet(line, line_len,
								   m.changelog[m.changelog_count],
								   UPDATE_MAX_SUMMARY_LEN)) {
				m.changelog_count++;
			}
		}
	}

	const char* dol_url = NULL;
	size_t dol_url_len = 0;
	struct update_url parsed_dol_url;
	if(!json_object_get_strict_cstr(obj, "dol_url", &dol_url, &dol_url_len)
	   || dol_url_len >= sizeof(m.dol_url)
	   || !update_url_parse(dol_url, &parsed_dol_url, NULL, 0))
		goto fail;
	snprintf(m.dol_url, sizeof(m.dol_url), "%s", dol_url);

	if(!json_get_exact_u64(obj, "dol_size", UPDATE_DOL_MIN_BYTES,
						   UPDATE_DOL_MAX_BYTES, &dol_sz))
		goto fail;
	m.dol_size = (uint32_t)dol_sz;

	const char* dol_sha = NULL;
	if(!json_object_get_strict_cstr(obj, "dol_sha256", &dol_sha, NULL)
	   || !copy_exact_hex_lower(dol_sha, UPDATE_SHA256_HEX_LEN, m.dol_sha256,
								sizeof(m.dol_sha256)))
		goto fail;

	/* Optional meta.xml: either both fields absent/null, or both valid. */
	JSON_Value* meta_url_v = json_object_get_value(obj, "meta_xml_url");
	JSON_Value* meta_sha_v = json_object_get_value(obj, "meta_xml_sha256");
	bool has_meta_url
		= meta_url_v && json_value_get_type(meta_url_v) != JSONNull;
	bool has_meta_sha
		= meta_sha_v && json_value_get_type(meta_sha_v) != JSONNull;
	if(has_meta_url != has_meta_sha)
		goto fail;
	if(has_meta_url) {
		const char* murl = NULL;
		size_t murl_len = 0;
		const char* msha = NULL;
		struct update_url parsed_meta_url;
		if(!json_value_get_strict_cstr(meta_url_v, &murl, &murl_len)
		   || !json_value_get_strict_cstr(meta_sha_v, &msha, NULL))
			goto fail;
		if(murl_len >= sizeof(m.meta_xml_url)
		   || !update_url_parse(murl, &parsed_meta_url, NULL, 0))
			goto fail;
		if(!copy_exact_hex_lower(msha, UPDATE_SHA256_HEX_LEN,
								 m.meta_xml_sha256, sizeof(m.meta_xml_sha256)))
			goto fail;
		snprintf(m.meta_xml_url, sizeof(m.meta_xml_url), "%s", murl);
		m.has_meta_xml = true;
	}

	/* Optional min_asset_schema (default 0). */
	JSON_Value* asset_v = json_object_get_value(obj, "min_asset_schema");
	if(asset_v && json_value_get_type(asset_v) != JSONNull) {
		uint64_t as = 0;
		if(!json_get_exact_u64(obj, "min_asset_schema", 0u, UINT32_MAX, &as))
			goto fail;
		m.min_asset_schema = (uint32_t)as;
	}

	/* Optional manual_update_required (default false). */
	JSON_Value* man_v = json_object_get_value(obj, "manual_update_required");
	if(man_v && json_value_get_type(man_v) != JSONNull) {
		if(json_value_get_type(man_v) != JSONBoolean)
			goto fail;
		m.manual_update_required = json_value_get_boolean(man_v) != 0;
	}

	json_value_free(root);
	root = NULL;

	/* 6. Anti-replay & anti-downgrade checks (evaluated on verified fields). */
	if(m.release_seq <= current_release_seq)
		return UPDATE_MANIFEST_ERR_REPLAY;

	if(cand_ver.prerelease || update_semver_compare(cand_ver, cur_ver) <= 0)
		return UPDATE_MANIFEST_ERR_NOT_NEWER;

	m.manual_only
		= m.manual_update_required || (m.min_asset_schema > current_asset_schema);

	*out = m;
	return UPDATE_MANIFEST_OK;

fail:
	if(root)
		json_value_free(root);
	memset(out, 0, sizeof(*out));
	return err;
}

enum update_manifest_err update_http_parse_signed_manifest(
	const char* raw_http, size_t raw_http_len,
	const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE], const char* current_version,
	uint64_t current_release_seq, uint32_t current_asset_schema,
	struct update_manifest* out) {
	if(!out)
		return UPDATE_MANIFEST_ERR_ARGS;
	memset(out, 0, sizeof(*out));

	if(!raw_http || !current_version)
		return UPDATE_MANIFEST_ERR_ARGS;

	struct update_semver cur_ver;
	if(!update_semver_parse(current_version, &cur_ver))
		return UPDATE_MANIFEST_ERR_ARGS;

	if(raw_http_len > UPDATE_HTTP_MAX_MANIFEST_RESPONSE_BYTES)
		return UPDATE_MANIFEST_ERR_TOO_LARGE;
	if(raw_http_len == 0)
		return UPDATE_MANIFEST_ERR_HTTP;
	if(cw_ed25519_pubkey_is_zero(pubkey))
		return UPDATE_MANIFEST_ERR_KEY_UNPROVISIONED;

	char* decoded = NULL;
	size_t decoded_len = 0;
	bool too_large = false;
	if(!decode_http_200_body(raw_http, raw_http_len,
							 UPDATE_HTTP_MAX_MANIFEST_RESPONSE_BYTES,
							 UPDATE_MANIFEST_MAX_BYTES, &decoded, &decoded_len,
							 &too_large)) {
		return too_large ? UPDATE_MANIFEST_ERR_TOO_LARGE
						 : UPDATE_MANIFEST_ERR_HTTP;
	}

	enum update_manifest_err res = update_manifest_verify_and_parse(
		decoded, decoded_len, pubkey, current_version, current_release_seq,
		current_asset_schema, out);
	free(decoded);
	return res;
}

bool update_manifest_sign_envelope(const uint8_t seed[CW_ED25519_SEED_SIZE],
								   const char* json_bytes, size_t json_len,
								   char* out_env, size_t out_cap,
								   size_t* out_len) {
	if(!seed || !json_bytes || json_len == 0 || !out_env)
		return false;
	if(json_len > UPDATE_MANIFEST_MAX_BYTES - UPDATE_MANIFEST_HEADER_LEN)
		return false;
	size_t total = UPDATE_MANIFEST_HEADER_LEN + json_len;
	if(total + 1u > out_cap)
		return false;

	uint8_t sig[CW_ED25519_SIG_SIZE];
	if(!cw_ed25519_sign_prefixed(
		   seed, (const uint8_t*)UPDATE_MANIFEST_DOMAIN_PREFIX,
		   UPDATE_MANIFEST_DOMAIN_LEN, (const uint8_t*)json_bytes, json_len,
		   sig))
		return false;

	memcpy(out_env, UPDATE_MANIFEST_HEADER_PREFIX, 7u);
	cw_hex_encode(sig, sizeof(sig), out_env + 7u);
	out_env[UPDATE_MANIFEST_HEADER_LEN - 1u] = '\n';
	memcpy(out_env + UPDATE_MANIFEST_HEADER_LEN, json_bytes, json_len);
	out_env[total] = '\0';
	if(out_len)
		*out_len = total;
	return true;
}

/* ---- Main-thread-only notice & apply-progress bridge -------------------- */

void update_notice_set_available(const char* version) {
	char norm[UPDATE_VERSION_STR_MAX];
	if(!copy_normalized_semver(version, norm, sizeof(norm), NULL)
	   && !copy_normalized_version(version, norm, sizeof(norm))) {
		update_notice_clear();
		return;
	}
	memset(&s_notice_manifest, 0, sizeof(s_notice_manifest));
	snprintf(s_notice_version, sizeof(s_notice_version), "%s", norm);
	s_notice_has_manifest = false;
	s_notice_available = true;
}

void update_notice_set_manifest(const struct update_manifest* manifest) {
	if(!manifest || !manifest->version[0]) {
		update_notice_clear();
		return;
	}
	char norm[UPDATE_VERSION_STR_MAX];
	if(!copy_normalized_semver(manifest->version, norm, sizeof(norm), NULL)) {
		update_notice_clear();
		return;
	}
	s_notice_manifest = *manifest;
	snprintf(s_notice_manifest.version, sizeof(s_notice_manifest.version), "%s",
			 norm);
	snprintf(s_notice_version, sizeof(s_notice_version), "%s", norm);
	s_notice_has_manifest = true;
	s_notice_available = true;
}

void update_notice_clear(void) {
	s_notice_available = false;
	s_notice_has_manifest = false;
	s_notice_version[0] = '\0';
	memset(&s_notice_manifest, 0, sizeof(s_notice_manifest));
}

bool update_notice_available(char* out_version, size_t out_cap) {
	if(!s_notice_available || !s_notice_version[0])
		return false;
	if(out_version && out_cap > 0)
		snprintf(out_version, out_cap, "%s", s_notice_version);
	return true;
}

bool update_notice_get_manifest(struct update_manifest* out) {
	if(!s_notice_available || !s_notice_has_manifest)
		return false;
	if(out)
		*out = s_notice_manifest;
	return true;
}

void update_apply_register_hooks(update_apply_start_hook_fn start_fn,
								 update_apply_cancel_hook_fn cancel_fn,
								 update_apply_available_hook_fn avail_fn) {
	s_apply_start_hook = start_fn;
	s_apply_cancel_hook = cancel_fn;
	s_apply_avail_hook = avail_fn;
}

bool update_apply_available(void) {
	if(!s_notice_available || !s_notice_has_manifest)
		return false;
	if(s_notice_manifest.manual_only || s_notice_manifest.manual_update_required)
		return false;
	if(!s_apply_start_hook || !s_apply_avail_hook)
		return false;
	return s_apply_avail_hook();
}

bool update_apply_request_start(void) {
	if(!update_apply_available())
		return false;
	return s_apply_start_hook();
}

void update_apply_request_cancel(void) {
	if(s_apply_cancel_hook)
		s_apply_cancel_hook();
}

void update_apply_publish_progress(const struct update_apply_progress* p) {
	if(!p)
		return;
	s_apply_progress = *p;
	s_apply_progress.message[sizeof(s_apply_progress.message) - 1u] = '\0';
}

void update_apply_get_progress(struct update_apply_progress* out) {
	if(!out)
		return;
	*out = s_apply_progress;
}

void update_apply_reset_progress(void) {
	memset(&s_apply_progress, 0, sizeof(s_apply_progress));
}
