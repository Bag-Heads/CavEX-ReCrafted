/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * CavEX: ReCrafted Wii Menu forwarder - storage device lookup & .bak recovery.
 * See fwd_device.h.
 */
#if !defined(_POSIX_C_SOURCE) && !defined(_WIN32) && !defined(GEKKO)
#define _POSIX_C_SOURCE 200809L
#endif

#include "fwd_device.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#ifndef _MSC_VER
#include <dirent.h>
#endif

#if defined(_MSC_VER)
#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif
#endif

#ifdef GEKKO
#include <fat.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/usbstorage.h>
#include <sdcard/wiisd_io.h>
#include <unistd.h>
#endif

#define FWD_DOL_TEXT_COUNT 7u
#define FWD_DOL_DATA_COUNT 11u
#define FWD_DOL_MAX_RANGES (FWD_DOL_TEXT_COUNT + FWD_DOL_DATA_COUNT + 1u)

#define FWD_DOL_TEXT_OFF_BASE 0x00u
#define FWD_DOL_DATA_OFF_BASE 0x1Cu
#define FWD_DOL_TEXT_ADDR_BASE 0x48u
#define FWD_DOL_DATA_ADDR_BASE 0x64u
#define FWD_DOL_TEXT_LEN_BASE 0x90u
#define FWD_DOL_DATA_LEN_BASE 0xACu
#define FWD_DOL_BSS_ADDR_OFF 0xD8u
#define FWD_DOL_BSS_LEN_OFF 0xDCu
#define FWD_DOL_ENTRY_OFF 0xE0u

/* Wii cached RAM banks (excluding exception vectors / OS globals < 0x80003100
 * and the unmapped hole [0x81800000, 0x90000000)). */
#define FWD_WII_MEM1_LO 0x80003100u
#define FWD_WII_MEM1_HI 0x81800000u
#define FWD_WII_MEM2_LO 0x90000000u
#define FWD_WII_MEM2_HI 0x94000000u

typedef struct fwd_mem_range {
	uint32_t start;
	uint32_t end;
	int is_text;
} fwd_mem_range;

static uint32_t read_be32(const unsigned char* p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		   ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int range_end_u32(uint32_t start, uint32_t len, uint32_t* end_out) {
	if(len == 0u || len > 0xffffffffu - start)
		return 0;
	*end_out = start + len;
	return 1;
}

static int range_in_wii_mem(uint32_t start, uint32_t end) {
	if(end <= start)
		return 0;
	if(start >= FWD_WII_MEM1_LO && end <= FWD_WII_MEM1_HI)
		return 1;
	if(start >= FWD_WII_MEM2_LO && end <= FWD_WII_MEM2_HI)
		return 1;
	return 0;
}

static int add_non_overlapping_range(fwd_mem_range* ranges, uint32_t* count,
									 uint32_t start, uint32_t end,
									 int is_text) {
	if(*count >= FWD_DOL_MAX_RANGES)
		return 0;
	for(uint32_t i = 0; i < *count; ++i) {
		if(start < ranges[i].end && ranges[i].start < end)
			return 0;
	}
	ranges[*count].start = start;
	ranges[*count].end = end;
	ranges[*count].is_text = is_text;
	(*count)++;
	return 1;
}

const char* fwd_device_argv0(fwd_device dev) {
	if(dev == FWD_DEVICE_SD)
		return FWD_SD_PATH;
	if(dev == FWD_DEVICE_USB)
		return FWD_USB_PATH;
	return NULL;
}

const char* fwd_device_dir(fwd_device dev) {
	if(dev == FWD_DEVICE_SD)
		return FWD_SD_DIR;
	if(dev == FWD_DEVICE_USB)
		return FWD_USB_DIR;
	return NULL;
}

const char* fwd_device_backup_path(fwd_device dev) {
	if(dev == FWD_DEVICE_SD)
		return FWD_SD_BACKUP_PATH;
	if(dev == FWD_DEVICE_USB)
		return FWD_USB_BACKUP_PATH;
	return NULL;
}

static char ascii_tolower(char c) {
	if(c >= 'A' && c <= 'Z')
		return (char)(c + ('a' - 'A'));
	return c;
}

static int ascii_ieq(const char* a, const char* b) {
	if(!a || !b)
		return 0;
	while(*a && *b) {
		if(ascii_tolower(*a) != ascii_tolower(*b))
			return 0;
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}

static int copy_cstr(char* dst, size_t dst_size, const char* src) {
	if(!dst || dst_size == 0)
		return 0;
	if(!src) {
		dst[0] = '\0';
		return 1;
	}
	size_t n = strlen(src);
	if(n >= dst_size)
		n = dst_size - 1u;
	memcpy(dst, src, n);
	dst[n] = '\0';
	return 1;
}

static int join_path(char* dst, size_t dst_size, const char* base,
					 const char* suffix) {
	if(!dst || dst_size == 0 || !base || !suffix)
		return 0;
	size_t blen = strlen(base);
	if(blen == 0)
		return 0;
	while(*suffix == '/')
		suffix++;
	size_t slen = strlen(suffix);
	if(slen == 0)
		return 0;
	while(blen > 1u && base[blen - 1u] == '/')
		blen--;
	int base_is_slash = (blen == 1u && base[0] == '/');
	size_t sep = base_is_slash ? 0u : 1u;
	if(blen + sep + slen >= dst_size)
		return 0;
	memcpy(dst, base, blen);
	if(sep)
		dst[blen] = '/';
	memcpy(dst + blen + sep, suffix, slen);
	dst[blen + sep + slen] = '\0';
	return 1;
}

static int path_is_reg_file(const char* path) {
	struct stat st;
	return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int path_is_dir(const char* path) {
	struct stat st;
	return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

int fwd_validate_dol_header(const unsigned char* header, size_t header_len,
							unsigned long file_size) {
	if(!header || header_len < FWD_DOL_HEADER_SIZE)
		return 0;
	if(file_size < FWD_DOL_HEADER_SIZE || file_size > FWD_DOL_MAX_BYTES)
		return 0;

	fwd_mem_range ranges[FWD_DOL_MAX_RANGES];
	uint32_t range_count = 0;
	uint32_t text_count = 0;

	for(uint32_t kind = 0; kind < 2u; ++kind) {
		uint32_t count = (kind == 0u) ? FWD_DOL_TEXT_COUNT : FWD_DOL_DATA_COUNT;
		uint32_t off_base =
			(kind == 0u) ? FWD_DOL_TEXT_OFF_BASE : FWD_DOL_DATA_OFF_BASE;
		uint32_t addr_base =
			(kind == 0u) ? FWD_DOL_TEXT_ADDR_BASE : FWD_DOL_DATA_ADDR_BASE;
		uint32_t len_base =
			(kind == 0u) ? FWD_DOL_TEXT_LEN_BASE : FWD_DOL_DATA_LEN_BASE;

		for(uint32_t i = 0; i < count; ++i) {
			uint32_t file_off = read_be32(header + off_base + i * 4u);
			uint32_t addr = read_be32(header + addr_base + i * 4u);
			uint32_t len = read_be32(header + len_base + i * 4u);
			if(len == 0u)
				continue;

			if(file_off < FWD_DOL_HEADER_SIZE)
				return 0;
			if((unsigned long)file_off > file_size ||
			   (unsigned long)len > file_size - (unsigned long)file_off)
				return 0;

			uint32_t end = 0;
			if(!range_end_u32(addr, len, &end) || !range_in_wii_mem(addr, end))
				return 0;
			if(!add_non_overlapping_range(ranges, &range_count, addr, end,
										  kind == 0u))
				return 0;
			if(kind == 0u)
				text_count++;
		}
	}

	if(text_count == 0u)
		return 0;

	uint32_t bss_addr = read_be32(header + FWD_DOL_BSS_ADDR_OFF);
	uint32_t bss_len = read_be32(header + FWD_DOL_BSS_LEN_OFF);
	if(bss_len > 0u) {
		uint32_t bss_end = 0;
		if(!range_end_u32(bss_addr, bss_len, &bss_end) ||
		   !range_in_wii_mem(bss_addr, bss_end))
			return 0;
		if(!add_non_overlapping_range(ranges, &range_count, bss_addr, bss_end,
									  0))
			return 0;
	}

	uint32_t entry = read_be32(header + FWD_DOL_ENTRY_OFF);
	if((entry & 3u) != 0u)
		return 0;
	for(uint32_t i = 0; i < range_count; ++i) {
		if(ranges[i].is_text && (ranges[i].end - ranges[i].start) >= 4u &&
		   entry >= ranges[i].start && entry <= ranges[i].end - 4u)
			return 1;
	}
	return 0;
}

static int regular_file_size_status(const char* path, unsigned long* size_out,
									fwd_slot_status* status_out) {
	struct stat st;
	if(!path || !size_out) {
		if(status_out)
			*status_out = FWD_SLOT_READ_ERROR;
		return 0;
	}
	if(stat(path, &st) != 0) {
		if(status_out)
			*status_out = (errno == ENOENT || errno == ENOTDIR)
							  ? FWD_SLOT_MISSING
							  : FWD_SLOT_READ_ERROR;
		return 0;
	}
	if(!S_ISREG(st.st_mode)) {
		if(status_out)
			*status_out = FWD_SLOT_READ_ERROR;
		return 0;
	}
	/* Check 64-bit st_size BEFORE narrowing to 32-bit unsigned long on
	 * PowerPC32 / Windows LLP64. */
	if(st.st_size < 0 || (uint64_t)st.st_size < (uint64_t)FWD_DOL_HEADER_SIZE) {
		if(status_out)
			*status_out = FWD_SLOT_TOO_SMALL;
		return 0;
	}
	if((uint64_t)st.st_size > (uint64_t)FWD_DOL_MAX_BYTES) {
		if(status_out)
			*status_out = FWD_SLOT_TOO_LARGE;
		return 0;
	}
	*size_out = (unsigned long)st.st_size;
	if(status_out)
		*status_out = FWD_SLOT_OK;
	return 1;
}

int fwd_probe_file_header_status(const char* path,
								 unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
								 unsigned long* size_out,
								 fwd_slot_status* status_out) {
	unsigned long size = 0;
	fwd_slot_status st = FWD_SLOT_READ_ERROR;
	if(!path || !hdr_out || !size_out) {
		if(status_out)
			*status_out = FWD_SLOT_READ_ERROR;
		return 0;
	}
	*size_out = 0;
	if(!regular_file_size_status(path, &size, &st)) {
		if(status_out)
			*status_out = st;
		return 0;
	}

	/* Bounded retry on transient SD/USB sector read error after fopen()
	 * succeeds (audit W5). Missing files never reach this loop. */
	for(unsigned attempt = 0; attempt < FWD_READ_RETRIES; ++attempt) {
		FILE* f = fopen(path, "rb");
		if(!f) {
			if(status_out)
				*status_out = (errno == ENOENT || errno == ENOTDIR)
								  ? FWD_SLOT_MISSING
								  : FWD_SLOT_READ_ERROR;
			return 0;
		}
		size_t n = fread(hdr_out, 1, FWD_DOL_HEADER_SIZE, f);
		int ok = (n == FWD_DOL_HEADER_SIZE && ferror(f) == 0);
		fclose(f);
		if(ok) {
			*size_out = size;
			if(status_out)
				*status_out = FWD_SLOT_OK;
			return 1;
		}
#ifdef GEKKO
		if(attempt + 1u < FWD_READ_RETRIES)
			usleep(50 * 1000);
#endif
	}

	if(status_out)
		*status_out = FWD_SLOT_READ_ERROR;
	return 0;
}

int fwd_probe_file_header(const char* path,
						  unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
						  unsigned long* size_out) {
	return fwd_probe_file_header_status(path, hdr_out, size_out, NULL);
}

int fwd_check_install_complete_dir(const char* app_dir) {
	char cfg_path[256];
	char assets_path[256];
	if(!app_dir || !app_dir[0])
		return 0;
	if(!join_path(cfg_path, sizeof(cfg_path), app_dir, "config_wii.json"))
		return 0;
	if(!join_path(assets_path, sizeof(assets_path), app_dir, "assets"))
		return 0;
	return path_is_reg_file(cfg_path) && path_is_dir(assets_path);
}

fwd_hint_kind fwd_detect_misplaced_install(const char* root_dir,
										   char* found_path,
										   size_t found_path_size) {
	char buf[256];
	char buf2[256];
	if(found_path && found_path_size)
		found_path[0] = '\0';
	if(!root_dir || !root_dir[0])
		return FWD_HINT_NONE;

	/* 1. Double-extracted release ZIP:
	 *    <root>/apps/cavex-recrafted/apps/cavex-recrafted/boot.dol
	 *    or extracted inside apps/:
	 *    <root>/apps/apps/cavex-recrafted/boot.dol */
	if(join_path(buf, sizeof(buf), root_dir,
				 "apps/cavex-recrafted/apps/cavex-recrafted/boot.dol")
	   && path_is_reg_file(buf)) {
		if(join_path(buf2, sizeof(buf2), root_dir,
					 "apps/cavex-recrafted/apps/cavex-recrafted"))
			copy_cstr(found_path, found_path_size, buf2);
		return FWD_HINT_NESTED_ZIP;
	}
	if(join_path(buf, sizeof(buf), root_dir,
				 "apps/apps/cavex-recrafted/boot.dol")
	   && path_is_reg_file(buf)) {
		if(join_path(buf2, sizeof(buf2), root_dir,
					 "apps/apps/cavex-recrafted"))
			copy_cstr(found_path, found_path_size, buf2);
		return FWD_HINT_NESTED_ZIP;
	}

	/* 2. Renamed/versioned folder inside <root>/apps/<other>/ containing BOTH
	 *    boot.dol and config_wii.json (CavEX signature, bounded dir scan). */
#ifndef _MSC_VER
	if(join_path(buf, sizeof(buf), root_dir, "apps")) {
		DIR* dir = opendir(buf);
		if(dir) {
			unsigned scanned_dirs = 0;
			struct dirent* ent;
			while(scanned_dirs < FWD_MAX_APPS_SCAN
				  && (ent = readdir(dir)) != NULL) {
				const char* name = ent->d_name;
				if(!name || name[0] == '\0' || strcmp(name, ".") == 0
				   || strcmp(name, "..") == 0
				   || ascii_ieq(name, "cavex-recrafted"))
					continue;
				char cand_dir[256];
				char cand_dol[256];
				char cand_cfg[256];
				if(!join_path(cand_dir, sizeof(cand_dir), buf, name))
					continue;
				if(!path_is_dir(cand_dir))
					continue;
				scanned_dirs++;
				if(!join_path(cand_dol, sizeof(cand_dol), cand_dir, "boot.dol")
				   || !join_path(cand_cfg, sizeof(cand_cfg), cand_dir,
								 "config_wii.json"))
					continue;
				if(path_is_reg_file(cand_dol) && path_is_reg_file(cand_cfg)) {
					copy_cstr(found_path, found_path_size, cand_dir);
					closedir(dir);
					return FWD_HINT_WRONG_APPS_DIR;
				}
			}
			closedir(dir);
		}
	}
#endif

	/* 3. Extracted directly to device root or <root>/cavex-recrafted/. */
	if(join_path(buf, sizeof(buf), root_dir, "boot.dol")
	   && join_path(buf2, sizeof(buf2), root_dir, "config_wii.json")
	   && path_is_reg_file(buf) && path_is_reg_file(buf2)) {
		copy_cstr(found_path, found_path_size, buf);
		return FWD_HINT_ROOT_EXTRACT;
	}
	if(join_path(buf, sizeof(buf), root_dir, "cavex-recrafted/boot.dol")
	   && join_path(buf2, sizeof(buf2), root_dir,
					"cavex-recrafted/config_wii.json")
	   && path_is_reg_file(buf) && path_is_reg_file(buf2)) {
		if(join_path(buf, sizeof(buf), root_dir, "cavex-recrafted"))
			copy_cstr(found_path, found_path_size, buf);
		return FWD_HINT_ROOT_EXTRACT;
	}

	/* 4. Canonical folder exists with CavEX files, and boot.dol is genuinely
	 *    absent (never fire when boot.dol exists but was corrupt/unreadable). */
	if(!(join_path(buf, sizeof(buf), root_dir,
				   "apps/cavex-recrafted/boot.dol")
		 && path_is_reg_file(buf))
	   && ((join_path(buf, sizeof(buf), root_dir,
					  "apps/cavex-recrafted/config_wii.json")
			&& path_is_reg_file(buf))
		   || (join_path(buf, sizeof(buf), root_dir,
						 "apps/cavex-recrafted/assets")
			   && path_is_dir(buf)))) {
		if(join_path(buf2, sizeof(buf2), root_dir, "apps/cavex-recrafted"))
			copy_cstr(found_path, found_path_size, buf2);
		return FWD_HINT_MISSING_DOL_IN_APP_DIR;
	}

	return FWD_HINT_NONE;
}

const char* fwd_slot_status_text(fwd_slot_status status) {
	switch(status) {
		case FWD_SLOT_NOT_CHECKED: return "not checked";
		case FWD_SLOT_MISSING: return "missing";
		case FWD_SLOT_TOO_SMALL: return "empty or truncated";
		case FWD_SLOT_TOO_LARGE: return "too large (>16 MB)";
		case FWD_SLOT_READ_ERROR: return "read error";
		case FWD_SLOT_BAD_HEADER: return "invalid or corrupt DOL";
		case FWD_SLOT_STAGE_FAILED: return "failed to load into memory";
		case FWD_SLOT_OK: return "ok";
	}
	return "unknown";
}

static int slot_is_corrupt_or_unreadable(fwd_slot_status st) {
	return st == FWD_SLOT_TOO_SMALL || st == FWD_SLOT_TOO_LARGE
		|| st == FWD_SLOT_READ_ERROR || st == FWD_SLOT_BAD_HEADER;
}

void fwd_format_diag_summary(const fwd_diag* diag, const char* fallback_reason,
							 char* headline, size_t headline_size, char* tip,
							 size_t tip_size) {
	if(headline && headline_size)
		headline[0] = '\0';
	if(tip && tip_size)
		tip[0] = '\0';

	if(fallback_reason && strcmp(fallback_reason, "ios_reload_failed") == 0) {
		copy_cstr(headline, headline_size, "Failed to reload IOS58.");
		copy_cstr(tip, tip_size,
				  "Ensure IOS58 is installed (System Menu 4.3 or IOS58 "
				  "Installer).");
		return;
	}
	if(fallback_reason
	   && strcmp(fallback_reason, "invalid_loader_stub") == 0) {
		copy_cstr(headline, headline_size, "Internal channel loader error.");
		copy_cstr(tip, tip_size,
				  "Reinstall the CavEX: ReCrafted channel WAD.");
		return;
	}

	if(!diag) {
		copy_cstr(headline, headline_size,
				  "Could not launch CavEX: ReCrafted.");
		copy_cstr(tip, tip_size,
				  "Extract the release ZIP to the root of your SD card or "
				  "USB drive.");
		return;
	}

	if(!diag->sd_mounted && !diag->usb_mounted) {
		if(diag->sd_present_unmountable) {
			copy_cstr(headline, headline_size,
					  "SD card detected, but it could not be mounted as "
					  "FAT32.");
			copy_cstr(tip, tip_size,
					  "Format the SD card as FAT32 (not exFAT/NTFS) and "
					  "check the lock switch.");
			return;
		}
		copy_cstr(headline, headline_size,
				  "No FAT32 SD card or USB drive was detected.");
		copy_cstr(tip, tip_size,
				  "Insert a FAT32 SD card, or plug a FAT32 USB drive into "
				  "port 0 (bottom/outer).");
		return;
	}

	if(diag->sd_primary == FWD_SLOT_STAGE_FAILED
	   || diag->usb_primary == FWD_SLOT_STAGE_FAILED
	   || diag->sd_backup == FWD_SLOT_STAGE_FAILED
	   || diag->usb_backup == FWD_SLOT_STAGE_FAILED) {
		copy_cstr(headline, headline_size,
				  "Found boot.dol, but staging it into memory failed.");
		copy_cstr(tip, tip_size,
				  "Re-copy boot.dol from the CavEX: ReCrafted release ZIP.");
		return;
	}

	if(slot_is_corrupt_or_unreadable(diag->sd_primary)) {
		if(headline && headline_size)
			snprintf(headline, headline_size,
					 "SD boot.dol is %s (and no valid backup found).",
					 fwd_slot_status_text(diag->sd_primary));
		copy_cstr(tip, tip_size,
				  "Re-copy boot.dol from the CavEX: ReCrafted release ZIP to "
				  "sd:/apps/cavex-recrafted/.");
		return;
	}
	if(slot_is_corrupt_or_unreadable(diag->usb_primary)) {
		if(headline && headline_size)
			snprintf(headline, headline_size,
					 "USB boot.dol is %s (and no valid backup found).",
					 fwd_slot_status_text(diag->usb_primary));
		copy_cstr(tip, tip_size,
				  "Re-copy boot.dol from the CavEX: ReCrafted release ZIP to "
				  "usb:/apps/cavex-recrafted/.");
		return;
	}
	if(slot_is_corrupt_or_unreadable(diag->sd_backup)) {
		if(headline && headline_size)
			snprintf(headline, headline_size,
					 "SD boot.dol.bak is %s (and boot.dol is missing).",
					 fwd_slot_status_text(diag->sd_backup));
		copy_cstr(tip, tip_size,
				  "Re-copy boot.dol from the CavEX: ReCrafted release ZIP to "
				  "sd:/apps/cavex-recrafted/.");
		return;
	}
	if(slot_is_corrupt_or_unreadable(diag->usb_backup)) {
		if(headline && headline_size)
			snprintf(headline, headline_size,
					 "USB boot.dol.bak is %s (and boot.dol is missing).",
					 fwd_slot_status_text(diag->usb_backup));
		copy_cstr(tip, tip_size,
				  "Re-copy boot.dol from the CavEX: ReCrafted release ZIP to "
				  "usb:/apps/cavex-recrafted/.");
		return;
	}

	switch(diag->hint_kind) {
		case FWD_HINT_NESTED_ZIP:
			copy_cstr(headline, headline_size,
					  "Game folder is double-nested inside "
					  "apps/cavex-recrafted/.");
			copy_cstr(tip, tip_size,
					  "Extract the release ZIP to the ROOT of your SD/USB, "
					  "not inside apps/.");
			return;
		case FWD_HINT_WRONG_APPS_DIR:
			copy_cstr(headline, headline_size,
					  "Found CavEX in the wrong apps/ folder.");
			copy_cstr(tip, tip_size,
					  "Rename that folder to apps/cavex-recrafted/ on your "
					  "SD or USB.");
			return;
		case FWD_HINT_ROOT_EXTRACT:
			copy_cstr(headline, headline_size,
					  "Found CavEX files outside apps/cavex-recrafted/.");
			copy_cstr(tip, tip_size,
					  "Move the game files into apps/cavex-recrafted/ on your "
					  "SD or USB.");
			return;
		case FWD_HINT_MISSING_DOL_IN_APP_DIR:
			copy_cstr(headline, headline_size,
					  "Found apps/cavex-recrafted/, but boot.dol is missing.");
			copy_cstr(tip, tip_size,
					  "Copy boot.dol from the CavEX: ReCrafted release ZIP "
					  "into apps/cavex-recrafted/.");
			return;
		case FWD_HINT_NONE: break;
	}

	copy_cstr(headline, headline_size,
			  "Could not find apps/cavex-recrafted/boot.dol on SD or USB.");
	copy_cstr(tip, tip_size,
			  "Extract the CavEX: ReCrafted ZIP to the root of your SD card "
			  "or USB drive.");
}

static int probe_and_accept_candidate(const fwd_storage_ops* ops,
									  fwd_device dev, const char* path,
									  unsigned long* size_out,
									  fwd_slot_status* status_out) {
	unsigned char header[FWD_DOL_HEADER_SIZE];
	unsigned long size = 0;
	fwd_slot_status st = FWD_SLOT_MISSING;
	if(!ops || (!ops->probe_dol_header && !ops->probe_dol_header_status)
	   || !path || !size_out) {
		if(status_out)
			*status_out = FWD_SLOT_READ_ERROR;
		return 0;
	}
	int probed;
	if(ops->probe_dol_header_status) {
		probed = ops->probe_dol_header_status(ops->ctx, path, header, &size,
											  &st);
	} else {
		probed = ops->probe_dol_header(ops->ctx, path, header, &size);
		st = probed ? FWD_SLOT_OK : FWD_SLOT_MISSING;
	}
	if(!probed) {
		if(status_out)
			*status_out = st;
		return 0;
	}
	if(!fwd_validate_dol_header(header, sizeof(header), size)) {
		if(status_out)
			*status_out = FWD_SLOT_BAD_HEADER;
		return 0;
	}
	if(ops->accept_dol && !ops->accept_dol(ops->accept_ctx, dev, path, size)) {
		if(status_out)
			*status_out = FWD_SLOT_STAGE_FAILED;
		return 0;
	}
	*size_out = size;
	if(status_out)
		*status_out = FWD_SLOT_OK;
	return 1;
}

fwd_device fwd_find_game_with_ops(const fwd_storage_ops* ops,
								  const char** path_out,
								  unsigned long* size_out,
								  int* used_backup_out) {
	if(path_out)
		*path_out = NULL;
	if(size_out)
		*size_out = 0;
	if(used_backup_out)
		*used_backup_out = 0;
	if(!ops || (!ops->probe_dol_header && !ops->probe_dol_header_status)
	   || !path_out || !size_out)
		return FWD_DEVICE_NONE;

	fwd_diag* diag = ops->diag;
	if(diag)
		memset(diag, 0, sizeof(*diag));

	/* Pass 1a (fast path): mount SD. If SD has a complete install (or
	 * completeness checking is disabled) and its primary boot.dol is accepted,
	 * USB is NEVER mounted. If SD is incomplete (e.g. stray boot.dol without
	 * config_wii.json/assets/), defer SD so a complete USB install wins. */
	int sd_ok = (ops->mount_sd && ops->mount_sd(ops->ctx)) ? 1 : 0;
	int sd_complete = 0;
	if(sd_ok)
		sd_complete = ops->is_install_complete
						  ? (ops->is_install_complete(ops->ctx, FWD_DEVICE_SD)
								 ? 1
								 : 0)
						  : 1;
	if(diag) {
		diag->sd_mounted = sd_ok;
		diag->sd_complete = sd_complete;
	}
	if(sd_ok && sd_complete
	   && probe_and_accept_candidate(ops, FWD_DEVICE_SD, FWD_SD_PATH, size_out,
									 diag ? &diag->sd_primary : NULL)) {
		*path_out = FWD_SD_PATH;
		return FWD_DEVICE_SD;
	}

	/* Pass 1b: mount USB and check USB primary (complete installs first). */
	int usb_ok = (ops->mount_usb && ops->mount_usb(ops->ctx)) ? 1 : 0;
	if(diag && diag->usb_wait_aborted) {
		*path_out = NULL;
		*size_out = 0;
		if(used_backup_out)
			*used_backup_out = 0;
		return FWD_DEVICE_NONE;
	}
	int usb_complete = 0;
	if(usb_ok)
		usb_complete = ops->is_install_complete
						   ? (ops->is_install_complete(ops->ctx, FWD_DEVICE_USB)
								  ? 1
								  : 0)
						   : 1;
	if(diag) {
		diag->usb_mounted = usb_ok;
		diag->usb_complete = usb_complete;
	}
	if(usb_ok && usb_complete
	   && probe_and_accept_candidate(ops, FWD_DEVICE_USB, FWD_USB_PATH,
									 size_out,
									 diag ? &diag->usb_primary : NULL)) {
		*path_out = FWD_USB_PATH;
		return FWD_DEVICE_USB;
	}

	/* Pass 2: recovery boot.dol.bak on complete installs (SD then USB). */
	if(sd_ok && sd_complete
	   && probe_and_accept_candidate(ops, FWD_DEVICE_SD, FWD_SD_BACKUP_PATH,
									 size_out,
									 diag ? &diag->sd_backup : NULL)) {
		*path_out = FWD_SD_BACKUP_PATH;
		if(used_backup_out)
			*used_backup_out = 1;
		return FWD_DEVICE_SD;
	}

	if(usb_ok && usb_complete
	   && probe_and_accept_candidate(ops, FWD_DEVICE_USB, FWD_USB_BACKUP_PATH,
									 size_out,
									 diag ? &diag->usb_backup : NULL)) {
		*path_out = FWD_USB_BACKUP_PATH;
		if(used_backup_out)
			*used_backup_out = 1;
		return FWD_DEVICE_USB;
	}

	/* Pass 3: fallback for incomplete installs (e.g. standalone/test boot.dol
	 * without config_wii.json or assets/), only when no complete install
	 * succeeded on either device. Same strict 2-pass order (primaries then
	 * backups). */
	if(ops->is_install_complete) {
		if(sd_ok && !sd_complete
		   && probe_and_accept_candidate(ops, FWD_DEVICE_SD, FWD_SD_PATH,
										 size_out,
										 diag ? &diag->sd_primary : NULL)) {
			*path_out = FWD_SD_PATH;
			return FWD_DEVICE_SD;
		}
		if(usb_ok && !usb_complete
		   && probe_and_accept_candidate(ops, FWD_DEVICE_USB, FWD_USB_PATH,
										 size_out,
										 diag ? &diag->usb_primary : NULL)) {
			*path_out = FWD_USB_PATH;
			return FWD_DEVICE_USB;
		}
		if(sd_ok && !sd_complete
		   && probe_and_accept_candidate(ops, FWD_DEVICE_SD, FWD_SD_BACKUP_PATH,
										 size_out,
										 diag ? &diag->sd_backup : NULL)) {
			*path_out = FWD_SD_BACKUP_PATH;
			if(used_backup_out)
				*used_backup_out = 1;
			return FWD_DEVICE_SD;
		}
		if(usb_ok && !usb_complete
		   && probe_and_accept_candidate(ops, FWD_DEVICE_USB,
										 FWD_USB_BACKUP_PATH, size_out,
										 diag ? &diag->usb_backup : NULL)) {
			*path_out = FWD_USB_BACKUP_PATH;
			if(used_backup_out)
				*used_backup_out = 1;
			return FWD_DEVICE_USB;
		}
	}

	*path_out = NULL;
	*size_out = 0;
	if(used_backup_out)
		*used_backup_out = 0;
	return FWD_DEVICE_NONE;
}

int fwd_read_file(const char* path, void* dst, unsigned long size) {
	if(!path || !dst || size == 0 || size > FWD_DOL_MAX_BYTES)
		return 0;
	if((unsigned long)(size_t)size != size)
		return 0;
	for(unsigned attempt = 0; attempt < FWD_READ_RETRIES; ++attempt) {
		FILE* f = fopen(path, "rb");
		if(!f)
			return 0;
		size_t n = fread(dst, 1, (size_t)size, f);
		int ok = (n == (size_t)size && ferror(f) == 0);
		fclose(f);
		if(ok)
			return 1;
#ifdef GEKKO
		if(attempt + 1u < FWD_READ_RETRIES)
			usleep(50 * 1000);
#endif
	}
	return 0;
}

#ifdef GEKKO
static int s_sd_started;
static int s_sd_mounted;
static int s_sd_present_unmountable;
static int s_usb_started;
static int s_usb_mounted;

typedef struct wii_find_ctx {
	fwd_wait_progress_fn wait_cb;
	void* wait_ctx;
	fwd_diag* diag;
} wii_find_ctx;

int fwd_wii_sd_was_present(void) {
	return s_sd_mounted || s_sd_present_unmountable;
}

int fwd_wii_sd_inserted(void) {
	if(s_sd_mounted)
		return __io_wiisd.isInserted() ? 1 : 0;
	if(!s_sd_started) {
		if(!__io_wiisd.startup())
			return 0;
		s_sd_started = 1;
	}
	if(__io_wiisd.isInserted())
		return 1;
	__io_wiisd.shutdown();
	s_sd_started = 0;
	return 0;
}

int fwd_wii_usb_inserted(void) {
	if(s_usb_mounted)
		return __io_usbstorage.isInserted() ? 1 : 0;
	if(!s_usb_started) {
		if(!__io_usbstorage.startup())
			return 0;
		s_usb_started = 1;
	}
	return __io_usbstorage.isInserted() ? 1 : 0;
}

static int wii_mount_sd(void* ctx) {
	wii_find_ctx* wctx = (wii_find_ctx*)ctx;
	if(s_sd_mounted)
		return 1;
	s_sd_present_unmountable = 0;

	/* Fast check: if no card is physically present in the SD slot, return
	 * immediately instead of paying 3x sidecar resetcard delays (~1.2 s) on
	 * every USB-only boot. */
	if(!__io_wiisd.startup() || !__io_wiisd.isInserted()) {
		__io_wiisd.shutdown();
		s_sd_started = 0;
		return 0;
	}
	s_sd_started = 1;

	/* Card IS physically present: retry FAT32 mount up to FWD_SD_MOUNT_RETRIES
	 * times for slow-settling SDHC/SDXC cards (0 ms extra when try 1 passes). */
	for(unsigned attempt = 0; attempt < FWD_SD_MOUNT_RETRIES; ++attempt) {
		if(fatMountSimple("sd", &__io_wiisd)) {
			s_sd_started = 1;
			s_sd_mounted = 1;
			return 1;
		}
		__io_wiisd.shutdown();
		s_sd_started = 0;
		if(attempt + 1u < FWD_SD_MOUNT_RETRIES)
			usleep(FWD_SD_RETRY_DELAY_MS * 1000u);
	}

	/* Card stayed physically inserted across retries, but FAT32 mount failed
	 * (e.g. exFAT / NTFS / unformatted SDXC card). Record so USB wait does not
	 * mistake the already-inserted card for a newly hot-plugged card. */
	s_sd_present_unmountable = 1;
	if(wctx && wctx->diag)
		wctx->diag->sd_present_unmountable = 1;
	return 0;
}

static int wii_mount_usb(void* ctx) {
	wii_find_ctx* wctx = (wii_find_ctx*)ctx;
	if(s_usb_mounted)
		return 1;

	/* Wait for both USB enumeration AND FAT mount inside the bounded 15 s
	 * budget so spinning USB HDDs that report isInserted() before their
	 * partition table is readable succeed cleanly. */
	u64 start = gettime();
	for(;;) {
		if(__io_usbstorage.startup()) {
			s_usb_started = 1;
			if(__io_usbstorage.isInserted()
			   && fatMountSimple("usb", &__io_usbstorage)) {
				s_usb_mounted = 1;
				return 1;
			}
		}

		unsigned elapsed = (unsigned)ticks_to_millisecs(
			diff_ticks(start, gettime()));
		if(wctx && wctx->wait_cb) {
			fwd_wait_action act = wctx->wait_cb(wctx->wait_ctx, elapsed,
												FWD_USB_WAIT_MS, s_sd_mounted);
			if(act == FWD_WAIT_CANCEL) {
				if(wctx->diag)
					wctx->diag->usb_wait_aborted = 1;
				return 0;
			}
			if(act == FWD_WAIT_SD_INSERTED) {
				if(wctx->diag) {
					wctx->diag->usb_wait_aborted = 1;
					wctx->diag->sd_inserted_during_wait = 1;
				}
				return 0;
			}
		}
		if(elapsed >= FWD_USB_WAIT_MS)
			return 0;
		usleep(FWD_USB_POLL_MS * 1000u);
	}
}

static int wii_probe_dol_header(void* ctx, const char* path,
								unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
								unsigned long* size_out) {
	(void)ctx;
	return fwd_probe_file_header(path, hdr_out, size_out);
}

static int wii_probe_dol_header_status(void* ctx, const char* path,
									   unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
									   unsigned long* size_out,
									   fwd_slot_status* status_out) {
	(void)ctx;
	return fwd_probe_file_header_status(path, hdr_out, size_out, status_out);
}

static int wii_is_install_complete(void* ctx, fwd_device dev) {
	(void)ctx;
	const char* dir = fwd_device_dir(dev);
	return dir ? fwd_check_install_complete_dir(dir) : 0;
}

fwd_device fwd_find_game_ex(fwd_accept_dol_fn accept_dol, void* accept_ctx,
							fwd_wait_progress_fn wait_cb, void* wait_ctx,
							fwd_diag* diag_out, const char** path_out,
							unsigned long* size_out, int* used_backup_out) {
	wii_find_ctx wctx;
	wctx.wait_cb = wait_cb;
	wctx.wait_ctx = wait_ctx;
	wctx.diag = diag_out;

	fwd_storage_ops ops;
	memset(&ops, 0, sizeof(ops));
	ops.ctx = &wctx;
	ops.mount_sd = wii_mount_sd;
	ops.mount_usb = wii_mount_usb;
	ops.probe_dol_header = wii_probe_dol_header;
	ops.probe_dol_header_status = wii_probe_dol_header_status;
	ops.is_install_complete = wii_is_install_complete;
	ops.accept_dol = accept_dol;
	ops.accept_ctx = accept_ctx;
	ops.diag = diag_out;

	fwd_device dev
		= fwd_find_game_with_ops(&ops, path_out, size_out, used_backup_out);

	/* On total failure, run bounded read-only misplaced-install scan while
	 * devices are still mounted so the error screen can name the exact fix.
	 * If SD only has the weak MISSING_DOL_IN_APP_DIR hint, still check USB so
	 * a stronger misplaced-install hint on USB is not shadowed. */
	if(dev == FWD_DEVICE_NONE && diag_out && !diag_out->usb_wait_aborted) {
		fwd_hint_kind hint = FWD_HINT_NONE;
		if(diag_out->sd_mounted)
			hint = fwd_detect_misplaced_install("sd:", diag_out->hint_path,
												sizeof(diag_out->hint_path));
		if(diag_out->usb_mounted
		   && (hint == FWD_HINT_NONE
			   || hint == FWD_HINT_MISSING_DOL_IN_APP_DIR)) {
			char usb_path[160];
			fwd_hint_kind usb_hint
				= fwd_detect_misplaced_install("usb:", usb_path,
											   sizeof(usb_path));
			if(usb_hint != FWD_HINT_NONE
			   && (hint == FWD_HINT_NONE
				   || usb_hint != FWD_HINT_MISSING_DOL_IN_APP_DIR)) {
				hint = usb_hint;
				copy_cstr(diag_out->hint_path, sizeof(diag_out->hint_path),
						  usb_path);
			}
		}
		diag_out->hint_kind = hint;
	}
	return dev;
}

fwd_device fwd_find_game_with_accept(fwd_accept_dol_fn accept_dol,
									 void* accept_ctx, const char** path_out,
									 unsigned long* size_out) {
	return fwd_find_game_ex(accept_dol, accept_ctx, NULL, NULL, NULL, path_out,
							size_out, NULL);
}

fwd_device fwd_find_game(const char** path_out, unsigned long* size_out) {
	return fwd_find_game_with_accept(NULL, NULL, path_out, size_out);
}

void fwd_release_devices(void) {
	if(s_sd_mounted) {
		fatUnmount("sd:/");
		s_sd_mounted = 0;
	}
	if(s_usb_mounted) {
		fatUnmount("usb:/");
		s_usb_mounted = 0;
	}
	__io_wiisd.shutdown();
	s_sd_started = 0;
	s_sd_present_unmountable = 0;
	if(s_usb_started) {
		__io_usbstorage.shutdown();
		s_usb_started = 0;
	}
}
#endif
