/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	End-to-end host integration tests for USB updating, Wii Menu WAD channel
	forwarder boot/recovery, and post-update MEM2 self-restart parity:
	  T1: WAD forwarder -> USB primary boot -> storage_select(usb, sd=1, usb=1)
	      -> wii_self_restart_prepare_context -> rebooted argv[0] byte-identical
	      to fwd_device_argv0(FWD_DEVICE_USB) -> stays pinned on usb:/ even when
	      SD is also mounted.
	  T2: Power-cut mid-USB swap (boot.dol missing, boot.dol.bak valid): WAD
	      Pass 2 boots usb:/apps/cavex-recrafted/boot.dol.bak with canonical
	      argv[0]="usb:/apps/cavex-recrafted/boot.dol" -> storage_home() resolves
	      "usb:/apps/cavex-recrafted" for boot recovery & future self-restarts.
	  T3: Same WAD -> SD -> self-restart -> SD round-trip parity.
*/

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dol_launch.h"
#include "fwd_device.h"
#include "platform/wii_self_restart.h"
#include "util.h"

static void put_be32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void make_valid_dol(uint8_t* buf, size_t size) {
	memset(buf, 0, size);
	uint32_t text_addr = 0x80004000u;
	uint32_t text_len = (uint32_t)(size - 0x100u);
	put_be32(buf + 0x00u, 0x100u);
	put_be32(buf + 0x48u, text_addr);
	put_be32(buf + 0x90u, text_len);
	put_be32(buf + 0xD8u, 0x80800000u);
	put_be32(buf + 0xDCu, 0x00200000u);
	put_be32(buf + 0xE0u, text_addr);
	put_be32(buf + 0x100u + CW_DOL_ARGV_MARKER_OFFSET, CW_DOL_ARGV_MAGIC);
}

struct mock_wad_fs {
	int sd_avail;
	int usb_avail;
	int present[4]; /* 0=SD pri, 1=SD bak, 2=USB pri, 3=USB bak */
	int corrupt[4];
	uint8_t valid_hdr[FWD_DOL_HEADER_SIZE];
	unsigned long valid_size;
};

static int m_mount_sd(void* ctx) {
	return ((struct mock_wad_fs*)ctx)->sd_avail;
}

static int m_mount_usb(void* ctx) {
	return ((struct mock_wad_fs*)ctx)->usb_avail;
}

static int m_probe_hdr(void* ctx, const char* path,
					   unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
					   unsigned long* size_out) {
	struct mock_wad_fs* fs = (struct mock_wad_fs*)ctx;
	const char* paths[4]
		= {FWD_SD_PATH, FWD_SD_BACKUP_PATH, FWD_USB_PATH, FWD_USB_BACKUP_PATH};
	for(int i = 0; i < 4; i++) {
		if(strcmp(path, paths[i]) == 0) {
			if(!fs->present[i])
				return 0;
			if(fs->corrupt[i]) {
				memset(hdr_out, 0x55, FWD_DOL_HEADER_SIZE);
				*size_out = fs->valid_size;
				return 1;
			}
			memcpy(hdr_out, fs->valid_hdr, FWD_DOL_HEADER_SIZE);
			*size_out = fs->valid_size;
			return 1;
		}
	}
	return 0;
}

static void verify_restart_roundtrip(const uint8_t* dol, size_t dol_size,
									 const char* expected_home,
									 const char* expected_argv0) {
	char dol_path[128], args_text[128];
	assert(wii_self_restart_build_paths(expected_home, dol_path,
										sizeof(dol_path), args_text,
										sizeof(args_text)));
	assert(strcmp(dol_path, expected_argv0) == 0);

	struct wii_self_restart_layout layout;
	assert(wii_self_restart_compute_layout(
		0x90000800u, 38u * 1024u * 1024u, sizeof(cw_dol_launch_context),
		dol_size, 256u, &layout));

	cw_dol_launch_context ctx;
	char reason[96] = {0};
	assert(wii_self_restart_prepare_context(
		dol, dol_size, dol_path, (uint32_t)layout.dol_addr,
		(uint32_t)layout.stack_top, &ctx, reason, sizeof(reason)));
	assert(ctx.magic == CW_DOL_LAUNCH_CONTEXT_MAGIC);
	assert(ctx.argv_argc == 1u);
	assert(strcmp(ctx.command_line, expected_argv0) == 0);
	assert(ctx.command_line_bytes == strlen(expected_argv0) + 2u);
	assert(ctx.command_line[strlen(expected_argv0) + 1u] == '\0');
	assert(cw_dol_launch_reserved_range_is_safe(
		&ctx, (uint32_t)layout.base, (uint32_t)layout.total, reason,
		sizeof(reason)));

	/* Feed the self-restart argv[0] back into storage_select() with BOTH SD and
	 * USB mounted: the rebooted game must stay pinned on the same device. */
	assert(storage_select(ctx.command_line, true, true));
	assert(strcmp(storage_home(), expected_home) == 0);
}

static void test_wad_usb_boot_and_self_restart_parity(void) {
	uint8_t dol[4096];
	make_valid_dol(dol, sizeof(dol));

	/* SD has a corrupt boot.dol + stale .bak; USB has a valid primary boot.dol.
	 * WAD forwarder Pass 1 MUST choose USB primary (never stale SD .bak). */
	struct mock_wad_fs fs;
	memset(&fs, 0, sizeof(fs));
	fs.sd_avail = 1;
	fs.usb_avail = 1;
	fs.present[0] = 1;
	fs.corrupt[0] = 1; /* corrupt SD primary */
	fs.present[1] = 1; /* stale SD .bak */
	fs.present[2] = 1; /* valid USB primary */
	memcpy(fs.valid_hdr, dol, FWD_DOL_HEADER_SIZE);
	fs.valid_size = (unsigned long)sizeof(dol);

	fwd_storage_ops ops;
	memset(&ops, 0, sizeof(ops));
	ops.ctx = &fs;
	ops.mount_sd = m_mount_sd;
	ops.mount_usb = m_mount_usb;
	ops.probe_dol_header = m_probe_hdr;

	const char* chosen = NULL;
	unsigned long chosen_sz = 0;
	int used_bak = -1;
	fwd_device dev = fwd_find_game_with_ops(&ops, &chosen, &chosen_sz, &used_bak);
	assert(dev == FWD_DEVICE_USB);
	assert(strcmp(chosen, FWD_USB_PATH) == 0);
	assert(used_bak == 0);

	const char* wad_argv0 = fwd_device_argv0(dev);
	assert(wad_argv0 && strcmp(wad_argv0, "usb:/apps/cavex-recrafted/boot.dol") == 0);

	/* CavEX boots with WAD's argv[0], selects usb:/apps/cavex-recrafted even
	 * with SD mounted, then self-restarts post-OTA and stays on USB. */
	assert(storage_select(wad_argv0, true, true));
	assert(strcmp(storage_home(), "usb:/apps/cavex-recrafted") == 0);
	verify_restart_roundtrip(dol, sizeof(dol), "usb:/apps/cavex-recrafted",
							 wad_argv0);
	puts("PASS T1: WAD -> USB primary -> OTA self-restart -> USB reboot parity");
}

static void test_wad_usb_power_cut_bak_recovery(void) {
	uint8_t dol[4096];
	make_valid_dol(dol, sizeof(dol));

	/* USB-only setup after simulated power cut mid-swap: boot.dol missing,
	 * boot.dol.bak valid. WAD Pass 2 recovers .bak and still passes canonical
	 * usb:/apps/cavex-recrafted/boot.dol so CavEX resolves USB home cleanly. */
	struct mock_wad_fs fs;
	memset(&fs, 0, sizeof(fs));
	fs.sd_avail = 0;
	fs.usb_avail = 1;
	fs.present[3] = 1; /* USB .bak only */
	memcpy(fs.valid_hdr, dol, FWD_DOL_HEADER_SIZE);
	fs.valid_size = (unsigned long)sizeof(dol);

	fwd_storage_ops ops;
	memset(&ops, 0, sizeof(ops));
	ops.ctx = &fs;
	ops.mount_sd = m_mount_sd;
	ops.mount_usb = m_mount_usb;
	ops.probe_dol_header = m_probe_hdr;

	const char* chosen = NULL;
	unsigned long chosen_sz = 0;
	int used_bak = -1;
	fwd_device dev = fwd_find_game_with_ops(&ops, &chosen, &chosen_sz, &used_bak);
	assert(dev == FWD_DEVICE_USB);
	assert(strcmp(chosen, FWD_USB_BACKUP_PATH) == 0);
	assert(used_bak == 1);

	const char* wad_argv0 = fwd_device_argv0(dev);
	assert(wad_argv0 && strcmp(wad_argv0, "usb:/apps/cavex-recrafted/boot.dol") == 0);
	assert(storage_select(wad_argv0, false, true));
	assert(strcmp(storage_home(), "usb:/apps/cavex-recrafted") == 0);
	verify_restart_roundtrip(dol, sizeof(dol), "usb:/apps/cavex-recrafted",
							 wad_argv0);
	puts("PASS T2: WAD -> USB .bak recovery -> canonical USB argv0 & self-restart");
}

static void test_wad_sd_boot_and_self_restart_parity(void) {
	uint8_t dol[4096];
	make_valid_dol(dol, sizeof(dol));

	struct mock_wad_fs fs;
	memset(&fs, 0, sizeof(fs));
	fs.sd_avail = 1;
	fs.usb_avail = 1;
	fs.present[0] = 1;
	fs.present[2] = 1;
	memcpy(fs.valid_hdr, dol, FWD_DOL_HEADER_SIZE);
	fs.valid_size = (unsigned long)sizeof(dol);

	fwd_storage_ops ops;
	memset(&ops, 0, sizeof(ops));
	ops.ctx = &fs;
	ops.mount_sd = m_mount_sd;
	ops.mount_usb = m_mount_usb;
	ops.probe_dol_header = m_probe_hdr;

	const char* chosen = NULL;
	unsigned long chosen_sz = 0;
	int used_bak = -1;
	fwd_device dev = fwd_find_game_with_ops(&ops, &chosen, &chosen_sz, &used_bak);
	assert(dev == FWD_DEVICE_SD);
	assert(strcmp(chosen, FWD_SD_PATH) == 0);
	assert(used_bak == 0);

	const char* wad_argv0 = fwd_device_argv0(dev);
	assert(wad_argv0 && strcmp(wad_argv0, "sd:/apps/cavex-recrafted/boot.dol") == 0);
	assert(storage_select(wad_argv0, true, true));
	assert(strcmp(storage_home(), "sd:/apps/cavex-recrafted") == 0);
	verify_restart_roundtrip(dol, sizeof(dol), "sd:/apps/cavex-recrafted",
							 wad_argv0);
	puts("PASS T3: WAD -> SD primary -> OTA self-restart -> SD reboot parity");
}

int main(void) {
	test_wad_usb_boot_and_self_restart_parity();
	test_wad_usb_power_cut_bak_recovery();
	test_wad_sd_boot_and_self_restart_parity();
	puts("ALL test_usb_wad_restart PASSED");
	return 0;
}
