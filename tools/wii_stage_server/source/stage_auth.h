#ifndef CAVEWII_STAGE_AUTH_H
#define CAVEWII_STAGE_AUTH_H

/* Shared subnet + token check primitives for the Wii stage server (main.c)
 * and its PC unit test (tests/test_stage_auth.c). Pure, header-only (static
 * inline), zero I/O -- deliberately dependency-free (stdint/string only) so
 * both sides compile it byte-identically.
 *
 * Backs the stage-server hardening deferred item (2026-09):
 *   (a) SUBNET gate -- accept only peers inside the console's own configured
 *       network (cw_stage_ip_in_subnet, called with the console's DHCP/static
 *       IP+netmask already parsed to host-order uint32_t by main.c's
 *       existing parse_ipv4()/configure_network()).
 *   (b) TOKEN gate -- constant-time match against the shared secret loaded
 *       from sd:/apps/cavex-recrafted/stage_token.txt (CW_STAGE_TOKEN_PATH) when
 *       that file is present on the card; a SOFT-LAUNCH no-op (never refuse,
 *       but say so via the CWAUTH1 reply) when the file is absent, because
 *       the live rig currently has no token provisioned -- see main.c's
 *       cw_stage_auth_gate() for the per-connection state machine that
 *       drives these two primitives, and stage_wii_dol.ps1 / provision_wii_
 *       sd.ps1 for the client/provisioning side.
 */

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "stage_manifest_paths.h"

#define CW_STAGE_TOKEN_MAX_BYTES 128
#define CW_STAGE_TOKEN_PATH "sd:/apps/cavex-recrafted/stage_token.txt"
/* Keep the old card secret protected throughout the folder migration. */
#define CW_STAGE_TOKEN_LEGACY_PATH "sd:/apps/CaveWii_v2/stage_token.txt"
#define CW_STAGE_TOKEN_OLD_CAVEX_PATH "sd:/apps/CavEX/stage_token.txt"

/* True iff `ip` is inside the same network as `local_ip` under `netmask`,
 * all as 32-bit host-order IPv4 addresses (e.g. from main.c's existing
 * parse_ipv4()). A netmask of 0 (network not yet configured) always returns
 * false -- refuse rather than silently accept every peer during the DHCP
 * settle window. */
static inline int cw_stage_ip_in_subnet(uint32_t ip, uint32_t local_ip,
										 uint32_t netmask) {
	if(netmask == 0)
		return 0;
	return (ip & netmask) == (local_ip & netmask);
}

/* Constant-time compare of two NUL-terminated ASCII tokens. Returns 1 if
 * equal (same length, same bytes), 0 otherwise. Iterates for
 * max(strlen(a), strlen(b)) bytes regardless of where -- or whether -- the
 * strings first differ, and folds a length mismatch into the same OR chain
 * as a byte mismatch, so neither the early-exit shape nor the return value
 * of a naive strcmp()/memcmp() leaks which prefix of a guessed token was
 * right over a LAN timing side-channel. NULL is treated as "never equal to
 * anything, including another NULL" -- a caller passing NULL has no token to
 * check against, which must never be treated as an auth pass. */
static inline int cw_stage_token_equal(const char* a, const char* b) {
	if(!a || !b)
		return 0;
	size_t la = 0, lb = 0;
	while(a[la])
		++la;
	while(b[lb])
		++lb;
	size_t max = la > lb ? la : lb;
	unsigned char diff = (unsigned char)(la != lb);
	for(size_t i = 0; i < max; ++i) {
		unsigned char ca = i < la ? (unsigned char)a[i] : 0;
		unsigned char cb = i < lb ? (unsigned char)b[i] : 0;
		diff = (unsigned char)(diff | (ca ^ cb));
	}
	return diff == 0;
}

/* Trims trailing '\n', '\r', ' ', '\t' off a token loaded from a file, in
 * place (fread()'d file content is not NUL-terminated newline-stripped the
 * way a hand-typed header line is). Leading whitespace is left alone on
 * purpose -- a token is an opaque shared secret, not a trimmed human
 * sentence, and silently eating a leading byte the operator typed would
 * make the file and the loaded token quietly disagree. */
static inline void cw_stage_token_trim(char* s) {
	if(!s)
		return;
	size_t n = 0;
	while(s[n])
		++n;
	while(n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
					s[n - 1] == ' ' || s[n - 1] == '\t')) {
		s[--n] = '\0';
	}
}

/* Case-insensitive byte compare -- FAT (this server's only filesystem) is
 * case-insensitive, so "SD:/APPS/x" and "sd:/apps/x" name the same file. A
 * case-SENSITIVE gate here would be a real bypass of the allow-list below,
 * not just a cosmetic gap: an attacker who can't write sd:/apps/cavex-recrafted/config.json can
 * still write sd:/CONFIG.JSON and land on the same inode. */
static inline int ci_eq(char a, char b) {
	return tolower((unsigned char)a) == tolower((unsigned char)b);
}

static inline int ci_has_prefix(const char* path, const char* prefix) {
	for(; *prefix; ++path, ++prefix) {
		if(!*path || !ci_eq(*path, *prefix))
			return 0;
	}
	return 1;
}

static inline int ci_streq(const char* a, const char* b) {
	for(; *a && *b; ++a, ++b) {
		if(!ci_eq(*a, *b))
			return 0;
	}
	return *a == *b;
}

/* 2026-08-31 DoS/unauth hardening: this used to be a ".."-blocklist, which
 * let any LAN host that can reach this DEV-ONLY tool's port read or
 * overwrite ANY file under sd:/ (including files this tool never touches --
 * priiloader config, other homebrew apps, the game's own save data outside
 * its normal write path) and, via CWRUN1, chainload an arbitrary uploaded
 * .dol as native code. This is now an ALLOW-LIST scoped to exactly the
 * targets the real PC-side drivers (the PS1 scripts under tools, see
 * stage_wii_dol.ps1 et al) and this file's own defaults use -- everything
 * else is rejected. Enumerated by grepping those PS1 drivers for
 * TargetPath/RemotePath literals plus this file's own CW_STAGE_MANIFEST_PATHS
 * table and prepare_run_ready() defaults:
 *
 *   sd:/apps/<name>/...   stage_wii_dol.ps1's -TargetPath default
 *                         sd:/apps/cavex-recrafted/boot.dol, its
 *                         sd:/apps/cavex-recrafted/cw_run_args.txt (also this
 *                         file's own CWRUNPREP1/CWRUN1 fallback dol/args
 *                         paths), and run_staged_wii_hardware.ps1's app-dir
 *                         fallback telemetry (sd:/apps/cavex-recrafted/
 *                         hang_report_N.txt, sd:/apps/cavex-recrafted/
 *                         fbguard_report.txt); run_wii_lighting_bench.ps1's
 *                         -TargetPath default sd:/apps/CaveWiiLightingBench/
 *                         boot.dol (a DIFFERENT app dir than CaveWii_v2 --
 *                         this is why the allow-list is the whole
 *                         sd:/apps/ tree, not literally just
 *                         sd:/apps/cavex-recrafted/); install_wii_proof_
 *                         launcher.ps1's own sd:/apps/CaveWiiStage/ tree
 *                         (today written by a direct card-reader copy, not
 *                         over this protocol, but kept open for a future
 *                         network reinstall and to keep CWFETCH1/CWMANIFEST1
 *                         able to read proof_launcher_manifest.json there).
 *   sd:/texturepacks/...  the 2026-08-30 splash-fix path this file's own
 *                         mkdir_parents() comment documents:
 *                         sd:/texturepacks/<pack>/title/splashes.txt and
 *                         sibling pack assets (PROJECT_MEMORY.md 2026-08-30
 *                         "SPLASH SIDE-QUEST" entry).
 *   sd:/assets/...        the game's TEXTURE PACK tree, anchored to the SD
 *                         ROOT (config.json's paths.texturepack default
 *                         "assets", commit 4b9caf4) -- e.g.
 *                         sd:/assets/art/kz.png for the painting atlas. This
 *                         is public game data the same as sd:/texturepacks/
 *                         above (shipped pack contents, never a secret), so
 *                         it needs the same CWSTAGE-write / CWFETCH1-read
 *                         access; added 2026-09-02 after the painting atlas
 *                         staged fine under sd:/apps/cavex-recrafted/assets/art/
 *                         but the game never looked there.
 *   exact root files      everything in CW_STAGE_MANIFEST_PATHS
 *                         (stage_manifest_paths.h) -- the boot-trace/hang/
 *                         fbguard/lighting-bench telemetry this tool already
 *                         declares as "known" via CWMANIFEST1, reused here as
 *                         the single source of truth instead of a second,
 *                         driftable copy of the same filename list. Covers
 *                         sd:/CAVEWII_PROOF_LAUNCHER.json,
 *                         sd:/apps/cavex-recrafted/cw_boot_trace.txt, sd:/apps/cavex-recrafted/hang_report.txt (plus
 *                         the numbered seq-suffix reports up to
 *                         WD_REPORT_SEQ_MAX), sd:/apps/cavex-recrafted/fbguard_report.txt, and
 *                         sd:/lighting_bench.txt.
 *
 * The ".." substring check is kept as a cheap belt-and-braces layer even
 * though the prefixes above already can't reach outside their own trees; a
 * bare "//" is also rejected since no legitimate driver-built path ever
 * contains an empty path segment. */
static inline int valid_sd_path(const char* path) {
	if(!path || strncmp(path, "sd:/", 4) != 0)
		return 0;
	if(strstr(path, "..") || strstr(path, "//"))
		return 0;

	/* The auth secret itself is never network-readable or -writable through
	 * this protocol, in any auth state -- otherwise an unauthenticated
	 * client could CWFETCH1 it to learn the token, or CWSTAGE-write it to
	 * plant a known one, once it IS provisioned. Checked ahead of the
	 * sd:/apps/ prefix below, which would otherwise allow it. */
	if(ci_streq(path, CW_STAGE_TOKEN_PATH) ||
	   ci_streq(path, CW_STAGE_TOKEN_LEGACY_PATH) ||
	   ci_streq(path, CW_STAGE_TOKEN_OLD_CAVEX_PATH))
		return 0;

	if(ci_has_prefix(path, "sd:/apps/") ||
	   ci_has_prefix(path, "sd:/texturepacks/") ||
	   ci_has_prefix(path, "sd:/beta/") ||
	   ci_has_prefix(path, "sd:/assets/"))
		return 1;

	for(size_t i = 0; i < CW_STAGE_MANIFEST_PATH_COUNT; ++i) {
		if(ci_streq(path, CW_STAGE_MANIFEST_PATHS[i]))
			return 1;
	}
	return 0;
}

/* Canonical FAT names only: aliases and alternate separators could bypass
 * the app/credential checks. Neither libfat nor this protocol uses symlinks. */
static inline int cw_stage_path_syntax(const char* path) {
    if(!path || strlen(path) > 255) return 0;
    const char* segment;
    if(!strncmp(path, "sd:/", 4)) segment = path + 4;
    else if(!strncmp(path, "usb:/", 5)) segment = path + 5;
    else return 0;
    if(strstr(segment, "..") || strstr(segment, "//")) return 0;
    for(const char* p = segment;; ++p) {
        unsigned char c = (unsigned char)*p;
        if(c && (c < 32 || c == 127 || strchr("\\:*?\"<>|~", c))) return 0;
        if(c == '/' || !c) {
            size_t n = (size_t)(p - segment);
            if(!n || segment[n-1] == '.' || segment[n-1] == ' ' ||
               (n == 15 && ci_has_prefix(segment, "stage_token.txt"))) return 0;
            if(!c) break;
            segment = p + 1;
        }
    }
    return 1;
}

static inline int cw_stage_usb_path(const char* path) {
    if(!cw_stage_path_syntax(path) || strncmp(path, "usb:/", 5)) return 0;
    return ci_has_prefix(path, "usb:/apps/cavex-recrafted/") ||
        ci_has_prefix(path, "usb:/apps/CavEX/") ||
        ci_streq(path, "usb:/config_wii.json") || ci_streq(path, "usb:/config.json") ||
        ci_has_prefix(path, "usb:/saves/") ||
        ci_has_prefix(path, "usb:/texturepacks/") || ci_has_prefix(path, "usb:/assets/");
}

enum cw_stage_legacy_scope {
    CW_STAGE_LEGACY_NONE, CW_STAGE_LEGACY_ROOT, CW_STAGE_LEGACY_CHILD,
    CW_STAGE_LEGACY_FILE
};

/* Root files are the union of the 0.1.0 and 0.1.1 public packages. */
static inline enum cw_stage_legacy_scope cw_stage_legacy_path(const char* path) {
    if(!cw_stage_path_syntax(path) || strncmp(path, "sd:/", 4))
        return CW_STAGE_LEGACY_NONE;
    static const char* const roots[] = {
        "sd:/apps/CavEX", "sd:/saves", "sd:/assets", "sd:/texturepacks", "sd:/stats"
    };
    static const char* const files[] = {
        "sd:/config.json", "sd:/config_wii.json", "sd:/LICENSE", "sd:/NOTICE",
        "sd:/provenance.json", "sd:/README-RELEASE.txt", "sd:/SHA256SUMS"
    };
    for(size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); ++i) {
        if(ci_has_prefix(path, roots[i])) {
            char boundary = path[strlen(roots[i])];
            if(!boundary) return CW_STAGE_LEGACY_ROOT;
            if(boundary == '/') return CW_STAGE_LEGACY_CHILD;
        }
    }
    for(size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        if(ci_streq(path, files[i])) return CW_STAGE_LEGACY_FILE;
    }
    return CW_STAGE_LEGACY_NONE;
}

static inline int cw_stage_read_path(const char* path) {
    enum cw_stage_legacy_scope legacy = cw_stage_legacy_path(path);
    return legacy == CW_STAGE_LEGACY_CHILD || legacy == CW_STAGE_LEGACY_FILE ||
        (valid_sd_path(path) && cw_stage_path_syntax(path)) || cw_stage_usb_path(path);
}

/* NULL authorizes a read. The caller probes only the selected USB root. */
static inline const char* cw_stage_read_reason(const char* path, int usb_ready) {
    if(!cw_stage_read_path(path)) return "bad_target";
    if(!strncmp(path, "usb:/", 5) && !usb_ready) return "device_missing";
    return NULL;
}

/* Mutations are confined to the current app on either device. */
static inline int cw_recrafted_write_path(const char* path) {
    return cw_stage_path_syntax(path) &&
        ((valid_sd_path(path) && ci_has_prefix(path, "sd:/apps/cavex-recrafted/")) ||
         ci_has_prefix(path, "usb:/apps/cavex-recrafted/"));
}

/* B5 fixture requests are explicit per request, never a session-wide grant.
 * Upstream binaries are data only: this scope is never used by RUN. */
static inline int cw_upstream_fixture_path(const char* path, int root_ok) {
    if(!cw_stage_path_syntax(path)) return 0;
    return ci_has_prefix(path, "sd:/apps/cavex/") ||
        ci_has_prefix(path, "usb:/apps/cavex/") ||
        (root_ok && (ci_streq(path, "sd:/apps/cavex") ||
                     ci_streq(path, "usb:/apps/cavex")));
}

static inline const char* cw_upstream_fixture_reason(const char* path, int usb_ready, int root_ok) {
    if(!cw_upstream_fixture_path(path, root_ok)) return "bad_target";
    if(!strncmp(path, "usb:/", 5) && !usb_ready) return "device_missing";
    return NULL;
}

/* PUT and DELETE may also access the legacy SD package. RUN checks its
 * ReCrafted-only paths separately. */
/* The app's data roots are directories, never PUT targets (STAGELIST-TP r2:
 * the read-only texturepacks tree root must not be replaceable by a file).
 * CWDELETE1 protects the same roots (stage_delete.h). */
static inline int cw_stage_recrafted_data_root(const char* path) {
    static const char* const roots[] = {"assets", "texturepacks", "beta"};
    const char* rest;
    if(ci_has_prefix(path, "sd:/apps/cavex-recrafted/")) rest = path + 25;
    else if(ci_has_prefix(path, "usb:/apps/cavex-recrafted/")) rest = path + 26;
    else return 0;
    for(size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); ++i) {
        size_t n = strlen(roots[i]);
        if(ci_has_prefix(rest, roots[i]) && (!rest[n] || (rest[n] == '/' && !rest[n + 1])))
            return 1;
    }
    return 0;
}

static inline const char* cw_stage_write_reason(const char* path, int usb_ready) {
    enum cw_stage_legacy_scope legacy = cw_stage_legacy_path(path);
    if(!cw_recrafted_write_path(path) &&
       legacy != CW_STAGE_LEGACY_CHILD && legacy != CW_STAGE_LEGACY_FILE)
        return "bad_target";
    if(cw_stage_recrafted_data_root(path)) return "bad_target";
    if(!strncmp(path, "usb:/", 5) && !usb_ready) return "device_missing";
    return NULL;
}

static inline const char* cw_stage_run_paths_reason(const char* dol_path,
        const char* args_path, int usb_ready) {
    if(!cw_recrafted_write_path(dol_path) || !cw_recrafted_write_path(args_path)) return "bad_target";
    if((strncmp(dol_path, "usb:/", 5) == 0) != (strncmp(args_path, "usb:/", 5) == 0)) return "bad_target";
    return cw_stage_write_reason(dol_path, usb_ready);
}

#endif
