/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Host C99 unit tests for the Wii Menu forwarder two-pass path search order,
 * accept_dol staging fallback precedence, boot.dol.bak power-cut recovery, and
 * Wii DOL header sanity validation (U4).
 *
 * Build & run on host (no devkitPPC / libogc required):
 *   gcc -std=c99 -Wall -Wextra -Werror -Ichannel/forwarder/source \
 *       channel/tests/test_forwarder_paths.c \
 *       channel/forwarder/source/fwd_device.c -o test_forwarder_paths
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "fwd_device.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define fwd_test_pid() _getpid()
#define fwd_test_mkdir(p) _mkdir(p)
#define fwd_test_rmdir(p) _rmdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define fwd_test_pid() getpid()
#define fwd_test_mkdir(p) mkdir((p), 0755)
#define fwd_test_rmdir(p) rmdir(p)
#endif

static int g_failures = 0;

#define CHECK(cond, msg)                                                 \
	do {                                                                 \
		if(!(cond)) {                                                    \
			fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__,    \
					(msg));                                              \
			g_failures++;                                                \
		}                                                                \
	} while(0)

static void write_be32(unsigned char* p, uint32_t v) {
	p[0] = (unsigned char)((v >> 24) & 0xffu);
	p[1] = (unsigned char)((v >> 16) & 0xffu);
	p[2] = (unsigned char)((v >> 8) & 0xffu);
	p[3] = (unsigned char)(v & 0xffu);
}

static void make_valid_dol_header(unsigned char hdr[FWD_DOL_HEADER_SIZE],
								  unsigned long* size_out) {
	memset(hdr, 0, FWD_DOL_HEADER_SIZE);
	/* Text 0: offset 0x100, addr 0x80004000, len 0x200 */
	write_be32(hdr + 0x00u, 0x00000100u);
	write_be32(hdr + 0x48u, 0x80004000u);
	write_be32(hdr + 0x90u, 0x00000200u);
	/* Data 0: offset 0x300, addr 0x80005000, len 0x100 */
	write_be32(hdr + 0x1Cu, 0x00000300u);
	write_be32(hdr + 0x64u, 0x80005000u);
	write_be32(hdr + 0xACu, 0x00000100u);
	/* BSS: addr 0x80006000, len 0x400 */
	write_be32(hdr + 0xD8u, 0x80006000u);
	write_be32(hdr + 0xDCu, 0x00000400u);
	/* Entry: 0x80004000 */
	write_be32(hdr + 0xE0u, 0x80004000u);
	if(size_out)
		*size_out = 0x400ul;
}

typedef struct mock_entry {
	const char* path;
	int present;
	unsigned long size;
	unsigned char header[FWD_DOL_HEADER_SIZE];
} mock_entry;

typedef struct mock_fs {
	int sd_available;
	int usb_available;
	int sd_mount_calls;
	int usb_mount_calls;
	int probe_count;
	const char* probed_paths[8];
	int accept_count;
	const char* accepted_paths[8];
	int reject_mask; /* bit 0=SD pri, 1=SD bak, 2=USB pri, 3=USB bak */
	mock_entry entries[4];
} mock_fs;

static void mock_fs_init(mock_fs* fs, int sd_avail, int usb_avail) {
	memset(fs, 0, sizeof(*fs));
	fs->sd_available = sd_avail;
	fs->usb_available = usb_avail;
	fs->entries[0].path = FWD_SD_PATH;
	fs->entries[1].path = FWD_SD_BACKUP_PATH;
	fs->entries[2].path = FWD_USB_PATH;
	fs->entries[3].path = FWD_USB_BACKUP_PATH;
}

static void mock_fs_put_valid(mock_fs* fs, int idx, unsigned long extra_bytes) {
	unsigned long sz = 0;
	make_valid_dol_header(fs->entries[idx].header, &sz);
	fs->entries[idx].present = 1;
	fs->entries[idx].size = sz + extra_bytes;
}

static void mock_fs_put_corrupt(mock_fs* fs, int idx, unsigned long size) {
	memset(fs->entries[idx].header, 0x55, FWD_DOL_HEADER_SIZE);
	fs->entries[idx].present = 1;
	fs->entries[idx].size = size;
}

static int mock_mount_sd(void* ctx) {
	mock_fs* fs = (mock_fs*)ctx;
	fs->sd_mount_calls++;
	return fs->sd_available;
}

static int mock_mount_usb(void* ctx) {
	mock_fs* fs = (mock_fs*)ctx;
	fs->usb_mount_calls++;
	return fs->usb_available;
}

static int mock_probe_header(void* ctx, const char* path,
							 unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
							 unsigned long* size_out) {
	mock_fs* fs = (mock_fs*)ctx;
	if(fs->probe_count < 8)
		fs->probed_paths[fs->probe_count++] = path;
	for(int i = 0; i < 4; ++i) {
		if(strcmp(fs->entries[i].path, path) == 0) {
			if(!fs->entries[i].present ||
			   fs->entries[i].size < FWD_DOL_HEADER_SIZE)
				return 0;
			memcpy(hdr_out, fs->entries[i].header, FWD_DOL_HEADER_SIZE);
			*size_out = fs->entries[i].size;
			return 1;
		}
	}
	return 0;
}

static int mock_accept_dol(void* ctx, fwd_device dev, const char* path,
						   unsigned long size) {
	mock_fs* fs = (mock_fs*)ctx;
	(void)dev;
	(void)size;
	if(fs->accept_count < 8)
		fs->accepted_paths[fs->accept_count++] = path;
	for(int i = 0; i < 4; ++i) {
		if(strcmp(fs->entries[i].path, path) == 0)
			return (fs->reject_mask & (1 << i)) ? 0 : 1;
	}
	return 0;
}

static fwd_storage_ops make_mock_ops(mock_fs* fs, int with_accept) {
	fwd_storage_ops ops;
	memset(&ops, 0, sizeof(ops));
	ops.ctx = fs;
	ops.mount_sd = mock_mount_sd;
	ops.mount_usb = mock_mount_usb;
	ops.probe_dol_header = mock_probe_header;
	if(with_accept) {
		ops.accept_dol = mock_accept_dol;
		ops.accept_ctx = fs;
	}
	return ops;
}

static void test_dol_header_validator(void) {
	unsigned char hdr[FWD_DOL_HEADER_SIZE];
	unsigned long sz = 0;

	/* Valid MEM1 DOL passes. */
	make_valid_dol_header(hdr, &sz);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 1,
		  "valid minimal DOL header passes");

	/* Adjacent non-overlapping sections (text ends at 0x80004200, data starts there) pass. */
	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x64u, 0x80004200u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 1,
		  "adjacent non-overlapping sections pass");

	/* Valid MEM2 section passes. */
	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x64u, 0x90001000u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 1,
		  "valid MEM2 data section passes");

	/* bss_len == 0 with arbitrary bss_addr passes (unused BSS). */
	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0xD8u, 0x00000000u);
	write_be32(hdr + 0xDCu, 0x00000000u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 1,
		  "zero-length BSS ignored");

	/* NULL / short buffer / 0-byte / truncated / oversized rejected. */
	CHECK(fwd_validate_dol_header(NULL, sizeof(hdr), sz) == 0,
		  "NULL header rejected");
	CHECK(fwd_validate_dol_header(hdr, 128u, sz) == 0,
		  "short header buffer rejected");
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), 0ul) == 0,
		  "0-byte file rejected");
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), 0x200ul) == 0,
		  "truncated file rejected");
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), FWD_DOL_MAX_BYTES + 1ul)
			  == 0,
		  "oversized file rejected");

	/* file_off < 256 and file_off + len uint32 overflow rejected. */
	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x00u, 0x80u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "file_off < 256 rejected");
	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x00u, 0xFFFFFF00u);
	write_be32(hdr + 0x90u, 0x00000200u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "file_off + len overflow rejected");

	/* Data-only DOL (no text section) rejected. */
	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x90u, 0u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "data-only DOL rejected");

	/* Unmapped hole, exception vectors, and boundary straddles rejected. */
	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x48u, 0x82000000u);
	write_be32(hdr + 0xE0u, 0x82000000u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "unmapped gap 0x82000000 rejected");

	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x48u, 0x80001000u);
	write_be32(hdr + 0xE0u, 0x80001000u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "exception-vector region < 0x80003100 rejected");

	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x64u, 0x800030FCu);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "section straddling 0x80003100 rejected");

	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x64u, 0x817FFF80u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "section straddling 0x81800000 rejected");

	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x64u, 0x93FFFF80u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "section straddling 0x94000000 rejected");

	/* Overlapping text & data sections rejected. */
	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x64u, 0x80004100u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "overlapping sections rejected");

	/* BSS validation: overlap, hole, < 0x80003100, and uint32 wraparound. */
	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0xD8u, 0x80005080u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "BSS overlapping data rejected");

	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0xD8u, 0x82000000u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "BSS in unmapped hole rejected");

	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0xD8u, 0x80002000u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "BSS below 0x80003100 rejected");

	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0xD8u, 0x93000000u);
	write_be32(hdr + 0xDCu, 0x80000000u); /* wraps uint32! */
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "BSS uint32 wraparound rejected");

	/* Entry outside text, at text end, unaligned, or text_len < 4 rejected. */
	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0xE0u, 0x80005000u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "entry in data section rejected");

	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0xE0u, 0x80004200u); /* exact text end (OOB) */
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "entry at exact text end rejected");

	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0xE0u, 0x80004002u);
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "unaligned entry rejected");

	make_valid_dol_header(hdr, &sz);
	write_be32(hdr + 0x90u, 2u); /* text len < 4 */
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), sz) == 0,
		  "text section < 4 bytes rejected");
}

static void test_sd_primary_wins_fast_without_usb_mount(void) {
	mock_fs fs;
	mock_fs_init(&fs, 1, 1);
	mock_fs_put_valid(&fs, 0, 128ul);
	mock_fs_put_valid(&fs, 1, 256ul);
	mock_fs_put_valid(&fs, 2, 512ul);

	fwd_storage_ops ops = make_mock_ops(&fs, 1);
	const char* path = NULL;
	unsigned long size = 0;
	int used_backup = -1;
	fwd_device dev = fwd_find_game_with_ops(&ops, &path, &size, &used_backup);

	CHECK(dev == FWD_DEVICE_SD, "SD primary wins");
	CHECK(path && strcmp(path, FWD_SD_PATH) == 0, "path is SD primary");
	CHECK(size == 0x400ul + 128ul, "SD primary size matches");
	CHECK(used_backup == 0, "used_backup is 0");
	CHECK(fs.sd_mount_calls == 1, "SD mounted once");
	CHECK(fs.usb_mount_calls == 0, "USB NOT mounted when SD primary valid");
	CHECK(fs.probe_count == 1, "only SD primary probed");
}

/* Regression for docs/audit_2026-12-04.md §3 #8:
 * A valid USB boot.dol MUST outrank a stale SD boot.dol.bak — whether SD
 * primary is 0-byte, corrupt >= 256 B (header-rejected), or header-valid yet
 * rejected by accept_dol (stage_dol_in_arena2)! */
static void test_usb_primary_beats_stale_sd_bak(void) {
	/* Case A: 0-byte SD primary + stale SD .bak + valid USB primary. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 1);
		mock_fs_put_corrupt(&fs, 0, 0ul);
		mock_fs_put_valid(&fs, 1, 111ul);
		mock_fs_put_valid(&fs, 2, 333ul);

		fwd_storage_ops ops = make_mock_ops(&fs, 0);
		const char* path = NULL;
		unsigned long size = 0;
		int used_backup = -1;
		fwd_device dev
			= fwd_find_game_with_ops(&ops, &path, &size, &used_backup);
		CHECK(dev == FWD_DEVICE_USB, "USB primary beats stale SD .bak (0B SD)");
		CHECK(path && strcmp(path, FWD_USB_PATH) == 0, "path is USB primary");
		CHECK(used_backup == 0, "used_backup is 0");
	}

	/* Case B: corrupt >= 256B SD primary (header-rejected) + stale SD .bak + valid USB primary. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 1);
		mock_fs_put_corrupt(&fs, 0, 4096ul);
		mock_fs_put_valid(&fs, 1, 111ul);
		mock_fs_put_valid(&fs, 2, 444ul);

		fwd_storage_ops ops = make_mock_ops(&fs, 0);
		const char* path = NULL;
		unsigned long size = 0;
		int used_backup = -1;
		fwd_device dev
			= fwd_find_game_with_ops(&ops, &path, &size, &used_backup);
		CHECK(dev == FWD_DEVICE_USB,
			  "USB primary beats stale SD .bak (corrupt 4KB SD)");
		CHECK(path && strcmp(path, FWD_USB_PATH) == 0, "path is USB primary");
		CHECK(size == 0x400ul + 444ul, "USB primary size matches");
		CHECK(used_backup == 0, "used_backup is 0");
		CHECK(fs.probe_count == 2, "Pass 1 probes SD primary then USB primary");
		CHECK(strcmp(fs.probed_paths[0], FWD_SD_PATH) == 0, "probe[0] SD");
		CHECK(strcmp(fs.probed_paths[1], FWD_USB_PATH) == 0, "probe[1] USB");
	}

	/* Case C: header-valid SD primary FAILS accept_dol (e.g. stage_dol_in_arena2)
	 * -> MUST proceed to USB primary in Pass 1 (never jump to stale SD .bak)! */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 1);
		mock_fs_put_valid(&fs, 0, 100ul);
		mock_fs_put_valid(&fs, 1, 111ul);
		mock_fs_put_valid(&fs, 2, 555ul);
		mock_fs_put_valid(&fs, 3, 666ul);
		fs.reject_mask = (1 << 0); /* reject SD primary during staging */

		fwd_storage_ops ops = make_mock_ops(&fs, 1);
		const char* path = NULL;
		unsigned long size = 0;
		int used_backup = -1;
		fwd_device dev
			= fwd_find_game_with_ops(&ops, &path, &size, &used_backup);
		CHECK(dev == FWD_DEVICE_USB,
			  "staging-rejected SD primary falls to USB primary before SD .bak");
		CHECK(path && strcmp(path, FWD_USB_PATH) == 0, "path is USB primary");
		CHECK(used_backup == 0, "used_backup is 0");
		CHECK(fs.accept_count == 2, "accept_dol tried SD primary then USB primary");
		CHECK(strcmp(fs.accepted_paths[0], FWD_SD_PATH) == 0, "accept[0] SD");
		CHECK(strcmp(fs.accepted_paths[1], FWD_USB_PATH) == 0, "accept[1] USB");
	}

	/* Case D: both primaries fail accept_dol, SD .bak fails accept_dol -> USB .bak wins! */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 1);
		mock_fs_put_valid(&fs, 0, 100ul);
		mock_fs_put_valid(&fs, 1, 200ul);
		mock_fs_put_valid(&fs, 2, 300ul);
		mock_fs_put_valid(&fs, 3, 400ul);
		fs.reject_mask = (1 << 0) | (1 << 2) | (1 << 1);

		fwd_storage_ops ops = make_mock_ops(&fs, 1);
		const char* path = NULL;
		unsigned long size = 0;
		int used_backup = -1;
		fwd_device dev
			= fwd_find_game_with_ops(&ops, &path, &size, &used_backup);
		CHECK(dev == FWD_DEVICE_USB, "cross-device fallback reaches USB .bak");
		CHECK(path && strcmp(path, FWD_USB_BACKUP_PATH) == 0,
			  "path is USB .bak");
		CHECK(used_backup == 1, "used_backup is 1");
		CHECK(fs.accept_count == 4, "accept_dol tried all 4 in strict 2-pass order");
		CHECK(strcmp(fs.accepted_paths[0], FWD_SD_PATH) == 0, "accept[0] SD");
		CHECK(strcmp(fs.accepted_paths[1], FWD_USB_PATH) == 0, "accept[1] USB");
		CHECK(strcmp(fs.accepted_paths[2], FWD_SD_BACKUP_PATH) == 0,
			  "accept[2] SD .bak");
		CHECK(strcmp(fs.accepted_paths[3], FWD_USB_BACKUP_PATH) == 0,
			  "accept[3] USB .bak");
	}
}

static void test_mount_failures_and_pass2_order(void) {
	/* 1. SD unavailable -> USB primary wins. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 0, 1);
		mock_fs_put_valid(&fs, 0, 100ul); /* unreachable on unmounted SD */
		mock_fs_put_valid(&fs, 2, 222ul);
		fwd_storage_ops ops = make_mock_ops(&fs, 0);
		const char* path = NULL;
		unsigned long size = 0;
		int used_backup = 0;
		fwd_device dev
			= fwd_find_game_with_ops(&ops, &path, &size, &used_backup);
		CHECK(dev == FWD_DEVICE_USB && strcmp(path, FWD_USB_PATH) == 0
				  && used_backup == 0,
			  "SD mount fail falls cleanly to USB primary");
	}

	/* 2. USB unavailable + corrupt SD primary -> SD .bak wins in Pass 2. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 0);
		mock_fs_put_corrupt(&fs, 0, 4096ul);
		mock_fs_put_valid(&fs, 1, 220ul);
		fwd_storage_ops ops = make_mock_ops(&fs, 0);
		const char* path = NULL;
		unsigned long size = 0;
		int used_backup = 0;
		fwd_device dev
			= fwd_find_game_with_ops(&ops, &path, &size, &used_backup);
		CHECK(dev == FWD_DEVICE_SD && strcmp(path, FWD_SD_BACKUP_PATH) == 0
				  && used_backup == 1,
			  "USB mount fail + corrupt SD primary recovers SD .bak");
		CHECK(strcmp(fwd_device_argv0(dev), FWD_SD_PATH) == 0,
			  "argv0 stays canonical FWD_SD_PATH on SD .bak");
	}

	/* 3. Both mounts fail -> FWD_DEVICE_NONE cleanly. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 0, 0);
		fwd_storage_ops ops = make_mock_ops(&fs, 0);
		const char* path = "sentinel";
		unsigned long size = 999ul;
		int used_backup = 1;
		fwd_device dev
			= fwd_find_game_with_ops(&ops, &path, &size, &used_backup);
		CHECK(dev == FWD_DEVICE_NONE && path == NULL && size == 0ul
				  && used_backup == 0,
			  "both mount failures return NONE cleanly");
	}

	/* 4. All 4 slots probed in strict 2-pass order when only USB .bak valid. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 1);
		mock_fs_put_corrupt(&fs, 0, 1024ul);
		mock_fs_put_corrupt(&fs, 1, 0ul);
		mock_fs_put_corrupt(&fs, 2, 2048ul);
		mock_fs_put_valid(&fs, 3, 512ul);

		fwd_storage_ops ops = make_mock_ops(&fs, 0);
		const char* path = NULL;
		unsigned long size = 0;
		int used_backup = 0;
		fwd_device dev
			= fwd_find_game_with_ops(&ops, &path, &size, &used_backup);
		CHECK(dev == FWD_DEVICE_USB, "USB .bak selected as 4th fallback");
		CHECK(path && strcmp(path, FWD_USB_BACKUP_PATH) == 0, "path USB .bak");
		CHECK(used_backup == 1, "used_backup is 1");
		CHECK(fs.probe_count == 4, "all 4 probed in strict 2-pass order");
		CHECK(strcmp(fs.probed_paths[0], FWD_SD_PATH) == 0, "probe[0] SD");
		CHECK(strcmp(fs.probed_paths[1], FWD_USB_PATH) == 0, "probe[1] USB");
		CHECK(strcmp(fs.probed_paths[2], FWD_SD_BACKUP_PATH) == 0,
			  "probe[2] SD .bak");
		CHECK(strcmp(fs.probed_paths[3], FWD_USB_BACKUP_PATH) == 0,
			  "probe[3] USB .bak");
		CHECK(strcmp(fwd_device_argv0(dev), FWD_USB_PATH) == 0,
			  "argv0 stays canonical FWD_USB_PATH on USB .bak");
		CHECK(fwd_device_argv0(FWD_DEVICE_NONE) == NULL, "NONE argv0 NULL");
		CHECK(fwd_device_backup_path(FWD_DEVICE_NONE) == NULL,
			  "NONE backup path NULL");
	}
}

static void test_real_file_probe_and_read(void) {
	char tmp_valid[128];
	char tmp_empty[128];
	snprintf(tmp_valid, sizeof(tmp_valid), "fwd_test_valid_%d.tmp",
			 (int)fwd_test_pid());
	snprintf(tmp_empty, sizeof(tmp_empty), "fwd_test_empty_%d.tmp",
			 (int)fwd_test_pid());

	unsigned char buf[0x400];
	unsigned long expected_size = 0;
	memset(buf, 0, sizeof(buf));
	make_valid_dol_header(buf, &expected_size);
	buf[0x100] = 0x4Eu;
	buf[0x3FF] = 0xA5u;

	FILE* f = fopen(tmp_valid, "wb");
	CHECK(f != NULL, "create temp valid DOL file");
	if(f) {
		CHECK(fwrite(buf, 1, sizeof(buf), f) == sizeof(buf),
			  "write temp valid DOL");
		fclose(f);
	}

	f = fopen(tmp_empty, "wb");
	CHECK(f != NULL, "create temp empty DOL file");
	if(f)
		fclose(f);

	unsigned char hdr[FWD_DOL_HEADER_SIZE];
	unsigned long probed_size = 0;
	CHECK(fwd_probe_file_header(tmp_empty, hdr, &probed_size) == 0,
		  "0-byte real file rejected");
	CHECK(fwd_probe_file_header(tmp_valid, hdr, &probed_size) == 1,
		  "valid real file accepted");
	CHECK(probed_size == expected_size, "probed real file size matches");
	CHECK(fwd_validate_dol_header(hdr, sizeof(hdr), probed_size) == 1,
		  "probed real DOL header validates");

	unsigned char readback[0x400];
	memset(readback, 0, sizeof(readback));
	CHECK(fwd_read_file(tmp_valid, readback, probed_size) == 1,
		  "fwd_read_file reads entire DOL");
	CHECK(fwd_read_file(tmp_valid, readback, FWD_DOL_MAX_BYTES + 1ul) == 0,
		  "fwd_read_file rejects oversized length");
	CHECK(memcmp(readback, buf, sizeof(buf)) == 0,
		  "fwd_read_file bytes match exactly");

	(void)remove(tmp_valid);
	(void)remove(tmp_empty);
}

typedef struct mock_complete_ctx {
	mock_fs* fs;
	int sd_complete;
	int usb_complete;
	fwd_diag* diag_to_abort;
} mock_complete_ctx;

static int mock_mount_sd_c(void* ctx) {
	return mock_mount_sd(((mock_complete_ctx*)ctx)->fs);
}

static int mock_mount_usb_c(void* ctx) {
	return mock_mount_usb(((mock_complete_ctx*)ctx)->fs);
}

static int mock_mount_usb_abort_c(void* ctx) {
	mock_complete_ctx* c = (mock_complete_ctx*)ctx;
	if(c->diag_to_abort)
		c->diag_to_abort->usb_wait_aborted = 1;
	return 0;
}

static int mock_probe_status_c(void* ctx, const char* path,
							   unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
							   unsigned long* size_out,
							   fwd_slot_status* status_out) {
	mock_fs* fs = ((mock_complete_ctx*)ctx)->fs;
	if(fs->probe_count < 8)
		fs->probed_paths[fs->probe_count++] = path;
	for(int i = 0; i < 4; ++i) {
		if(strcmp(fs->entries[i].path, path) == 0) {
			if(!fs->entries[i].present) {
				if(status_out)
					*status_out = FWD_SLOT_MISSING;
				return 0;
			}
			if(fs->entries[i].size < FWD_DOL_HEADER_SIZE) {
				if(status_out)
					*status_out = FWD_SLOT_TOO_SMALL;
				return 0;
			}
			memcpy(hdr_out, fs->entries[i].header, FWD_DOL_HEADER_SIZE);
			*size_out = fs->entries[i].size;
			if(status_out)
				*status_out = FWD_SLOT_OK;
			return 1;
		}
	}
	if(status_out)
		*status_out = FWD_SLOT_MISSING;
	return 0;
}

static int mock_is_complete_c(void* ctx, fwd_device dev) {
	mock_complete_ctx* c = (mock_complete_ctx*)ctx;
	if(dev == FWD_DEVICE_SD)
		return c->sd_complete;
	if(dev == FWD_DEVICE_USB)
		return c->usb_complete;
	return 0;
}

static void test_completeness_aware_attachment(void) {
	/* 1. Complete SD wins fast without mounting USB. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 1);
		mock_fs_put_valid(&fs, 0, 100ul);
		mock_fs_put_valid(&fs, 2, 200ul);
		mock_complete_ctx cc = {&fs, 1, 1, NULL};
		fwd_diag diag;
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.is_install_complete = mock_is_complete_c;
		ops.diag = &diag;

		const char* path = NULL;
		unsigned long sz = 0;
		int bak = -1;
		fwd_device dev = fwd_find_game_with_ops(&ops, &path, &sz, &bak);
		CHECK(dev == FWD_DEVICE_SD && strcmp(path, FWD_SD_PATH) == 0,
			  "complete SD primary wins fast");
		CHECK(fs.usb_mount_calls == 0,
			  "USB not mounted when complete SD primary succeeds");
		CHECK(diag.sd_mounted == 1 && diag.sd_complete == 1
				  && diag.sd_primary == FWD_SLOT_OK,
			  "diag records complete SD OK");
	}

	/* 2. Partial/stray SD boot.dol (incomplete) + complete USB -> USB wins! */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 1);
		mock_fs_put_valid(&fs, 0, 100ul); /* stray SD boot.dol only */
		mock_fs_put_valid(&fs, 2, 333ul); /* complete USB install */
		mock_complete_ctx cc = {&fs, 0, 1, NULL};
		fwd_diag diag;
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.is_install_complete = mock_is_complete_c;
		ops.diag = &diag;

		const char* path = NULL;
		unsigned long sz = 0;
		int bak = -1;
		fwd_device dev = fwd_find_game_with_ops(&ops, &path, &sz, &bak);
		CHECK(dev == FWD_DEVICE_USB && strcmp(path, FWD_USB_PATH) == 0
				  && bak == 0,
			  "complete USB primary beats incomplete stray SD boot.dol");
		CHECK(diag.sd_complete == 0 && diag.usb_complete == 1,
			  "diag distinguishes incomplete SD vs complete USB");
	}

	/* 3. Incomplete SD + complete USB with corrupt primary + valid USB .bak
	 *    -> complete USB .bak beats incomplete SD! */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 1);
		mock_fs_put_valid(&fs, 0, 100ul);
		mock_fs_put_corrupt(&fs, 2, 4096ul);
		mock_fs_put_valid(&fs, 3, 444ul);
		mock_complete_ctx cc = {&fs, 0, 1, NULL};
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.is_install_complete = mock_is_complete_c;

		const char* path = NULL;
		unsigned long sz = 0;
		int bak = -1;
		fwd_device dev = fwd_find_game_with_ops(&ops, &path, &sz, &bak);
		CHECK(dev == FWD_DEVICE_USB && strcmp(path, FWD_USB_BACKUP_PATH) == 0
				  && bak == 1,
			  "complete USB .bak beats incomplete SD boot.dol");
	}

	/* 4. Complete SD with corrupt primary + valid SD .bak + incomplete USB
	 *    -> complete SD .bak beats incomplete stray USB! */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 1);
		mock_fs_put_corrupt(&fs, 0, 4096ul);
		mock_fs_put_valid(&fs, 1, 222ul);
		mock_fs_put_valid(&fs, 2, 333ul);
		mock_complete_ctx cc = {&fs, 1, 0, NULL};
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.is_install_complete = mock_is_complete_c;

		const char* path = NULL;
		unsigned long sz = 0;
		int bak = -1;
		fwd_device dev = fwd_find_game_with_ops(&ops, &path, &sz, &bak);
		CHECK(dev == FWD_DEVICE_SD && strcmp(path, FWD_SD_BACKUP_PATH) == 0
				  && bak == 1,
			  "complete SD .bak beats incomplete stray USB boot.dol");
	}

	/* 5. Standalone/incomplete SD boot.dol with no USB -> Pass 3 fallback boots SD. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 0);
		mock_fs_put_valid(&fs, 0, 128ul);
		mock_complete_ctx cc = {&fs, 0, 0, NULL};
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.is_install_complete = mock_is_complete_c;

		const char* path = NULL;
		unsigned long sz = 0;
		int bak = -1;
		fwd_device dev = fwd_find_game_with_ops(&ops, &path, &sz, &bak);
		CHECK(dev == FWD_DEVICE_SD && strcmp(path, FWD_SD_PATH) == 0
				  && bak == 0,
			  "Pass 3 falls back to standalone incomplete SD boot.dol");
	}

	/* 6. usb_wait_aborted MUST stop Pass 2 (SD .bak) AND Pass 3 (incomplete SD)
	 *    so Power/Reset/GC B cancel never falls through and launches the game! */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 0);
		mock_fs_put_corrupt(&fs, 0, 4096ul);
		mock_fs_put_valid(&fs, 1, 222ul); /* valid SD .bak */
		fwd_diag diag;
		mock_complete_ctx cc = {&fs, 1, 0, &diag};
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_abort_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.is_install_complete = mock_is_complete_c;
		ops.diag = &diag;

		const char* path = "sentinel";
		unsigned long sz = 999ul;
		int bak = 1;
		fwd_device dev = fwd_find_game_with_ops(&ops, &path, &sz, &bak);
		CHECK(dev == FWD_DEVICE_NONE && path == NULL && sz == 0ul && bak == 0,
			  "usb_wait_aborted stops Pass 2 SD .bak fallback");
	}
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 0);
		mock_fs_put_valid(&fs, 0, 128ul); /* valid incomplete SD primary */
		fwd_diag diag;
		mock_complete_ctx cc = {&fs, 0, 0, &diag};
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_abort_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.is_install_complete = mock_is_complete_c;
		ops.diag = &diag;

		const char* path = "sentinel";
		unsigned long sz = 999ul;
		int bak = 1;
		fwd_device dev = fwd_find_game_with_ops(&ops, &path, &sz, &bak);
		CHECK(dev == FWD_DEVICE_NONE && path == NULL && sz == 0ul && bak == 0,
			  "usb_wait_aborted stops Pass 3 incomplete SD fallback");
	}
}

static void test_diag_and_status_classification(void) {
	char head[128];
	char tip[160];

	/* 1. Fatal reasons format cleanly. */
	fwd_format_diag_summary(NULL, "ios_reload_failed", head, sizeof(head), tip,
							sizeof(tip));
	CHECK(strstr(head, "IOS58") != NULL && strstr(tip, "IOS58") != NULL,
		  "ios_reload_failed explains IOS58");

	fwd_format_diag_summary(NULL, "invalid_loader_stub", head, sizeof(head),
							tip, sizeof(tip));
	CHECK(strstr(tip, "WAD") != NULL,
		  "invalid_loader_stub recommends WAD reinstall");

	/* 2. Neither SD nor USB mounted. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 0, 0);
		mock_complete_ctx cc = {&fs, 0, 0, NULL};
		fwd_diag diag;
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.diag = &diag;

		const char* path = NULL;
		unsigned long sz = 0;
		CHECK(fwd_find_game_with_ops(&ops, &path, &sz, NULL) == FWD_DEVICE_NONE,
			  "no media returns NONE");
		fwd_format_diag_summary(&diag, NULL, head, sizeof(head), tip,
								sizeof(tip));
		CHECK(strstr(head, "No FAT32") != NULL && strstr(tip, "port 0") != NULL,
			  "no-media headline & port-0 tip");
	}

	/* 3. Corrupt SD boot.dol without backup -> reports invalid DOL, NOT 'not found'. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 0);
		mock_fs_put_corrupt(&fs, 0, 4096ul);
		mock_complete_ctx cc = {&fs, 1, 0, NULL};
		fwd_diag diag;
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.diag = &diag;

		const char* path = NULL;
		unsigned long sz = 0;
		CHECK(fwd_find_game_with_ops(&ops, &path, &sz, NULL) == FWD_DEVICE_NONE,
			  "corrupt SD without .bak returns NONE");
		CHECK(diag.sd_primary == FWD_SLOT_BAD_HEADER,
			  "diag classifies corrupt SD header");
		fwd_format_diag_summary(&diag, NULL, head, sizeof(head), tip,
								sizeof(tip));
		CHECK(strstr(head, "invalid or corrupt DOL") != NULL,
			  "corrupt SD headline reports bad DOL");
	}

	/* 4. 0-byte SD boot.dol without backup -> reports empty or truncated. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 0);
		mock_fs_put_corrupt(&fs, 0, 0ul);
		mock_complete_ctx cc = {&fs, 1, 0, NULL};
		fwd_diag diag;
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.diag = &diag;

		const char* path = NULL;
		unsigned long sz = 0;
		CHECK(fwd_find_game_with_ops(&ops, &path, &sz, NULL) == FWD_DEVICE_NONE,
			  "0-byte SD without .bak returns NONE");
		CHECK(diag.sd_primary == FWD_SLOT_TOO_SMALL,
			  "diag classifies 0-byte SD as TOO_SMALL");
		fwd_format_diag_summary(&diag, NULL, head, sizeof(head), tip,
								sizeof(tip));
		CHECK(strstr(head, "empty or truncated") != NULL,
			  "0-byte SD headline reports empty/truncated");
	}

	/* 5. Staging rejection -> FWD_SLOT_STAGE_FAILED. */
	{
		mock_fs fs;
		mock_fs_init(&fs, 1, 0);
		mock_fs_put_valid(&fs, 0, 128ul);
		fs.reject_mask = (1 << 0);
		mock_complete_ctx cc = {&fs, 1, 0, NULL};
		fwd_diag diag;
		fwd_storage_ops ops;
		memset(&ops, 0, sizeof(ops));
		ops.ctx = &cc;
		ops.mount_sd = mock_mount_sd_c;
		ops.mount_usb = mock_mount_usb_c;
		ops.probe_dol_header_status = mock_probe_status_c;
		ops.accept_dol = mock_accept_dol;
		ops.accept_ctx = &fs;
		ops.diag = &diag;

		const char* path = NULL;
		unsigned long sz = 0;
		CHECK(fwd_find_game_with_ops(&ops, &path, &sz, NULL) == FWD_DEVICE_NONE,
			  "rejected stage returns NONE");
		CHECK(diag.sd_primary == FWD_SLOT_STAGE_FAILED,
			  "diag classifies staging failure");
		fwd_format_diag_summary(&diag, "arena2_no_space", head, sizeof(head),
								tip, sizeof(tip));
		CHECK(strstr(head, "staging") != NULL,
			  "staging failure headline mentions staging");
	}

	/* 6. Unmountable (exFAT/NTFS) SDXC card produces FAT32 format tip. */
	{
		fwd_diag diag;
		memset(&diag, 0, sizeof(diag));
		diag.sd_present_unmountable = 1;
		fwd_format_diag_summary(&diag, NULL, head, sizeof(head), tip,
								sizeof(tip));
		CHECK(strstr(head, "FAT32") != NULL && strstr(tip, "exFAT") != NULL,
			  "unmountable SDXC card explains FAT32 format");
	}

	/* 7. Missing boot.dol + corrupt boot.dol.bak reports corrupt .bak. */
	{
		fwd_diag diag;
		memset(&diag, 0, sizeof(diag));
		diag.sd_mounted = 1;
		diag.sd_complete = 1;
		diag.sd_primary = FWD_SLOT_MISSING;
		diag.sd_backup = FWD_SLOT_BAD_HEADER;
		fwd_format_diag_summary(&diag, NULL, head, sizeof(head), tip,
								sizeof(tip));
		CHECK(strstr(head, "boot.dol.bak") != NULL
				  && strstr(head, "invalid or corrupt DOL") != NULL,
			  "corrupt SD .bak headline names boot.dol.bak");
	}
}

static void write_stub_file(const char* path) {
	FILE* f = fopen(path, "wb");
	CHECK(f != NULL, "create stub file");
	if(f) {
		fputc('x', f);
		fclose(f);
	}
}

static void test_completeness_and_misplaced_hints(void) {
	char root[128];
	char p1[256], p2[256], p3[256], p4[256], p5[256], p6[256];
	char found[160];
	char head[128], tip[160];

	snprintf(root, sizeof(root), "fwd_test_tree_%d", (int)fwd_test_pid());
	CHECK(fwd_test_mkdir(root) == 0, "mkdir temp root");

	/* Empty root -> no hint. */
	CHECK(fwd_detect_misplaced_install(root, found, sizeof(found))
			  == FWD_HINT_NONE,
		  "empty root yields FWD_HINT_NONE");

	/* Completeness helper on real dir. */
	snprintf(p1, sizeof(p1), "%s/appcheck", root);
	snprintf(p2, sizeof(p2), "%s/appcheck/config_wii.json", root);
	snprintf(p3, sizeof(p3), "%s/appcheck/assets", root);
	CHECK(fwd_test_mkdir(p1) == 0, "mkdir appcheck");
	CHECK(fwd_check_install_complete_dir(p1) == 0,
		  "empty app dir is incomplete");
	write_stub_file(p2);
	CHECK(fwd_check_install_complete_dir(p1) == 0,
		  "app dir without assets/ is incomplete");
	write_stub_file(p3); /* regular file named assets, not a directory! */
	CHECK(fwd_check_install_complete_dir(p1) == 0,
		  "regular file named assets does not satisfy dir check");
	(void)remove(p3);
	CHECK(fwd_test_mkdir(p3) == 0, "mkdir assets");
	CHECK(fwd_check_install_complete_dir(p1) == 1,
		  "config_wii.json + assets/ dir is complete");
	(void)remove(p2);
	(void)fwd_test_rmdir(p3);
	(void)fwd_test_rmdir(p1);

	/* Real-file status probing: missing vs 0-byte vs directory. */
	unsigned char hdr[FWD_DOL_HEADER_SIZE];
	unsigned long sz = 0;
	fwd_slot_status st = FWD_SLOT_NOT_CHECKED;
	snprintf(p1, sizeof(p1), "%s/does_not_exist.dol", root);
	CHECK(fwd_probe_file_header_status(p1, hdr, &sz, &st) == 0
			  && st == FWD_SLOT_MISSING,
		  "missing file classified as FWD_SLOT_MISSING");
	CHECK(fwd_probe_file_header_status(root, hdr, &sz, &st) == 0
			  && st == FWD_SLOT_READ_ERROR,
		  "directory path classified as FWD_SLOT_READ_ERROR");
	snprintf(p1, sizeof(p1), "%s/tiny.dol", root);
	write_stub_file(p1);
	CHECK(fwd_probe_file_header_status(p1, hdr, &sz, &st) == 0
			  && st == FWD_SLOT_TOO_SMALL,
		  "1-byte file classified as FWD_SLOT_TOO_SMALL");
	(void)remove(p1);

	/* Hint 1: Root extract (<root>/boot.dol + config_wii.json). */
	snprintf(p1, sizeof(p1), "%s/boot.dol", root);
	snprintf(p2, sizeof(p2), "%s/config_wii.json", root);
	write_stub_file(p1);
	write_stub_file(p2);
	CHECK(fwd_detect_misplaced_install(root, found, sizeof(found))
			  == FWD_HINT_ROOT_EXTRACT,
		  "detects root extraction");
	CHECK(strstr(found, "boot.dol") != NULL, "root hint reports path");
	(void)remove(p1);
	(void)remove(p2);

	/* Hint 2: Wrong apps/<other>/ folder (ignores unrelated homebrew and
	 * non-dir clutter files like .DS_Store). */
	snprintf(p1, sizeof(p1), "%s/apps", root);
	snprintf(p2, sizeof(p2), "%s/apps/other_hb", root);
	snprintf(p3, sizeof(p3), "%s/apps/other_hb/boot.dol", root);
	snprintf(p4, sizeof(p4), "%s/apps/CavEX-0.1.3", root);
	snprintf(p5, sizeof(p5), "%s/apps/CavEX-0.1.3/boot.dol", root);
	snprintf(p6, sizeof(p6), "%s/apps/CavEX-0.1.3/config_wii.json", root);
	CHECK(fwd_test_mkdir(p1) == 0 && fwd_test_mkdir(p2) == 0
			  && fwd_test_mkdir(p4) == 0,
		  "mkdir apps test folders");
	write_stub_file(p3);
	CHECK(fwd_detect_misplaced_install(root, found, sizeof(found))
			  == FWD_HINT_NONE,
		  "unrelated homebrew app in apps/ is ignored");
#ifndef _MSC_VER
	write_stub_file(p5);
	write_stub_file(p6);
	CHECK(fwd_detect_misplaced_install(root, found, sizeof(found))
			  == FWD_HINT_WRONG_APPS_DIR,
		  "detects renamed CavEX folder in apps/");
	CHECK(strstr(found, "CavEX-0.1.3") != NULL,
		  "wrong-apps hint names exact misplaced folder");
	(void)remove(p5);
	(void)remove(p6);
#endif
	(void)remove(p3);
	(void)fwd_test_rmdir(p2);
	(void)fwd_test_rmdir(p4);

	/* Hint 2b: ZIP extracted inside apps/ -> apps/apps/cavex-recrafted/boot.dol. */
	snprintf(p2, sizeof(p2), "%s/apps/apps", root);
	snprintf(p3, sizeof(p3), "%s/apps/apps/cavex-recrafted", root);
	snprintf(p4, sizeof(p4), "%s/apps/apps/cavex-recrafted/boot.dol", root);
	CHECK(fwd_test_mkdir(p2) == 0 && fwd_test_mkdir(p3) == 0,
		  "mkdir apps/apps/cavex-recrafted");
	write_stub_file(p4);
	CHECK(fwd_detect_misplaced_install(root, found, sizeof(found))
			  == FWD_HINT_NESTED_ZIP,
		  "detects apps/apps/cavex-recrafted/boot.dol nested ZIP");
	CHECK(strstr(found, "apps/apps/cavex-recrafted") != NULL,
		  "apps/apps hint reports exact nested path");
	(void)remove(p4);
	(void)fwd_test_rmdir(p3);
	(void)fwd_test_rmdir(p2);

	/* Hint 3: Canonical apps/cavex-recrafted/ exists, missing boot.dol;
	 * MUST NOT fire when boot.dol already exists! */
	snprintf(p2, sizeof(p2), "%s/apps/cavex-recrafted", root);
	snprintf(p3, sizeof(p3), "%s/apps/cavex-recrafted/config_wii.json", root);
	snprintf(p4, sizeof(p4), "%s/apps/cavex-recrafted/boot.dol", root);
	CHECK(fwd_test_mkdir(p2) == 0, "mkdir canonical app dir");
	write_stub_file(p3);
	write_stub_file(p4);
	CHECK(fwd_detect_misplaced_install(root, found, sizeof(found))
			  == FWD_HINT_NONE,
		  "Check 4 does not false-positive when boot.dol already exists");
	(void)remove(p4);
	CHECK(fwd_detect_misplaced_install(root, found, sizeof(found))
			  == FWD_HINT_MISSING_DOL_IN_APP_DIR,
		  "detects canonical folder missing boot.dol");

	/* Hint 4: Double-nested ZIP takes priority over missing boot.dol! */
	snprintf(p4, sizeof(p4), "%s/apps/cavex-recrafted/apps", root);
	snprintf(p5, sizeof(p5), "%s/apps/cavex-recrafted/apps/cavex-recrafted",
			 root);
	snprintf(p6, sizeof(p6),
			 "%s/apps/cavex-recrafted/apps/cavex-recrafted/boot.dol", root);
	CHECK(fwd_test_mkdir(p4) == 0 && fwd_test_mkdir(p5) == 0,
		  "mkdir nested zip path");
	write_stub_file(p6);
	fwd_hint_kind nested = fwd_detect_misplaced_install(root, found,
														sizeof(found));
	CHECK(nested == FWD_HINT_NESTED_ZIP, "detects double-nested ZIP extract");
	{
		fwd_diag d;
		memset(&d, 0, sizeof(d));
		d.sd_mounted = 1;
		d.sd_primary = FWD_SLOT_MISSING;
		d.hint_kind = nested;
		fwd_format_diag_summary(&d, NULL, head, sizeof(head), tip, sizeof(tip));
		CHECK(strstr(head, "double-nested") != NULL
				  && strstr(tip, "ROOT") != NULL,
			  "nested-ZIP summary gives exact fix");
	}

	/* Clean up temp tree completely. */
	(void)remove(p6);
	(void)fwd_test_rmdir(p5);
	(void)fwd_test_rmdir(p4);
	(void)remove(p3);
	(void)fwd_test_rmdir(p2);
	(void)fwd_test_rmdir(p1);
	(void)fwd_test_rmdir(root);
}

int main(void) {
	test_dol_header_validator();
	test_sd_primary_wins_fast_without_usb_mount();
	test_usb_primary_beats_stale_sd_bak();
	test_mount_failures_and_pass2_order();
	test_real_file_probe_and_read();
	test_completeness_aware_attachment();
	test_diag_and_status_classification();
	test_completeness_and_misplaced_hints();

	if(g_failures != 0) {
		fprintf(stderr, "test_forwarder_paths: %d failure(s)\n", g_failures);
		return 1;
	}
	printf("test_forwarder_paths: ALL PASSED\n");
	return 0;
}
