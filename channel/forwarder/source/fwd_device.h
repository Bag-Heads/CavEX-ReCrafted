/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * CavEX: ReCrafted Wii Menu forwarder - storage device lookup & .bak recovery.
 *
 * Two-pass search order (primaries first, recovery backups second) so a stale
 * sd:/apps/cavex-recrafted/boot.dol.bak NEVER outranks a valid
 * usb:/apps/cavex-recrafted/boot.dol:
 *   Pass 1 (primaries):
 *     1. sd:/apps/cavex-recrafted/boot.dol   (fast path: USB is not mounted)
 *     2. usb:/apps/cavex-recrafted/boot.dol
 *   Pass 2 (power-cut recovery, only when no device has a valid primary):
 *     3. sd:/apps/cavex-recrafted/boot.dol.bak
 *     4. usb:/apps/cavex-recrafted/boot.dol.bak
 *
 * The mount names are strictly "sd" and "usb" because the game accepts only
 * the argv0 prefixes "sd:/" and "usb:/" (source/util.c). Even when booting
 * boot.dol.bak, argv[0] remains the canonical boot.dol path on that device.
 *
 * The header validator and path-selection logic have no libogc dependency so
 * they can be compiled and unit-tested directly on a PC host (C99).
 */
#ifndef CAVEX_FWD_DEVICE_H
#define CAVEX_FWD_DEVICE_H

#include <stddef.h>

#define FWD_SD_DIR "sd:/apps/cavex-recrafted"
#define FWD_USB_DIR "usb:/apps/cavex-recrafted"
#define FWD_SD_PATH "sd:/apps/cavex-recrafted/boot.dol"
#define FWD_USB_PATH "usb:/apps/cavex-recrafted/boot.dol"
#define FWD_SD_BACKUP_PATH "sd:/apps/cavex-recrafted/boot.dol.bak"
#define FWD_USB_BACKUP_PATH "usb:/apps/cavex-recrafted/boot.dol.bak"

#define FWD_DOL_HEADER_SIZE 256u
#define FWD_DOL_MAX_BYTES (16ul * 1024ul * 1024ul)

/* How long a USB drive may take to spin up and mount FAT after startup. */
#define FWD_USB_WAIT_MS 15000u
#define FWD_USB_POLL_MS 250u

/* Bounded cold-boot SD mount retry and transient sector-read retry counts. */
#define FWD_SD_MOUNT_RETRIES 3u
#define FWD_SD_RETRY_DELAY_MS 150u
#define FWD_READ_RETRIES 2u
#define FWD_MAX_APPS_SCAN 64u

typedef enum fwd_device {
	FWD_DEVICE_NONE = 0,
	FWD_DEVICE_SD = 1,
	FWD_DEVICE_USB = 2
} fwd_device;

typedef enum fwd_slot_status {
	FWD_SLOT_NOT_CHECKED = 0,
	FWD_SLOT_MISSING = 1,
	FWD_SLOT_TOO_SMALL = 2,
	FWD_SLOT_TOO_LARGE = 3,
	FWD_SLOT_READ_ERROR = 4,
	FWD_SLOT_BAD_HEADER = 5,
	FWD_SLOT_STAGE_FAILED = 6,
	FWD_SLOT_OK = 7
} fwd_slot_status;

typedef enum fwd_hint_kind {
	FWD_HINT_NONE = 0,
	FWD_HINT_NESTED_ZIP = 1,
	FWD_HINT_WRONG_APPS_DIR = 2,
	FWD_HINT_ROOT_EXTRACT = 3,
	FWD_HINT_MISSING_DOL_IN_APP_DIR = 4
} fwd_hint_kind;

typedef enum fwd_wait_action {
	FWD_WAIT_CONTINUE = 0,
	FWD_WAIT_CANCEL = 1,
	FWD_WAIT_SD_INSERTED = 2
} fwd_wait_action;

/* Optional progress hook invoked while waiting for slow USB spin-up/mount.
 * Returning FWD_WAIT_CANCEL stops waiting immediately; FWD_WAIT_SD_INSERTED
 * stops waiting so the caller can immediately retry SD from Pass 1. */
typedef fwd_wait_action (*fwd_wait_progress_fn)(void* ctx, unsigned elapsed_ms,
												unsigned limit_ms,
												int sd_mounted);

/* Structured search/staging diagnostics populated on every lookup so error
 * screens can explain exactly what happened instead of a generic failure. */
typedef struct fwd_diag {
	int sd_mounted;
	int sd_present_unmountable; /* card physically inserted, FAT32 mount failed */
	int usb_mounted;
	int sd_complete;
	int usb_complete;
	fwd_slot_status sd_primary;
	fwd_slot_status sd_backup;
	fwd_slot_status usb_primary;
	fwd_slot_status usb_backup;
	int usb_wait_aborted;
	int sd_inserted_during_wait;
	fwd_hint_kind hint_kind;
	char hint_path[160];
} fwd_diag;

/* Optional full-candidate acceptance callback (e.g. stage_dol_in_arena2).
 * Invoked ONLY after a candidate passes probe_dol_header and
 * fwd_validate_dol_header. Returning 0 causes the two-pass loop to continue
 * to the next candidate in strict order (SD primary -> USB primary -> SD .bak
 * -> USB .bak). */
typedef int (*fwd_accept_dol_fn)(void* ctx, fwd_device dev, const char* path,
								 unsigned long size);

/* Host-testable storage callbacks used by fwd_find_game_with_ops(). */
typedef struct fwd_storage_ops {
	void* ctx;
	int (*mount_sd)(void* ctx);
	int (*mount_usb)(void* ctx);
	/* Stats `path` and reads its first FWD_DOL_HEADER_SIZE bytes into hdr_out.
	 * Returns 1 if `path` is a readable regular file of size in
	 * [FWD_DOL_HEADER_SIZE, FWD_DOL_MAX_BYTES] (setting *size_out to the total
	 * file size), or 0 if missing, unreadable, non-regular, too small, or too
	 * large. */
	int (*probe_dol_header)(void* ctx, const char* path,
							unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
							unsigned long* size_out);
	/* Optional: if non-NULL, candidate is accepted iff accept_dol() returns 1. */
	fwd_accept_dol_fn accept_dol;
	void* accept_ctx;
	/* Optional: like probe_dol_header, plus reports exact failure status for
	 * diagnostics (missing vs 0-byte/truncated vs oversized vs read error). */
	int (*probe_dol_header_status)(void* ctx, const char* path,
								   unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
								   unsigned long* size_out,
								   fwd_slot_status* status_out);
	/* Optional: returns 1 if `dev` holds a complete CavEX install
	 * (config_wii.json + assets/), 0 if incomplete. When non-NULL, complete
	 * installs (primaries then .bak) are preferred before falling back to an
	 * incomplete install, so a stray partial SD folder never shadows a
	 * complete USB install. When NULL, all mounted devices count as complete. */
	int (*is_install_complete)(void* ctx, fwd_device dev);
	/* Optional: if non-NULL, populated with per-device mount/completeness and
	 * per-slot probe/header/stage statuses. */
	fwd_diag* diag;
} fwd_storage_ops;

/* Returns the canonical argv[0] for `dev` (FWD_SD_PATH or FWD_USB_PATH), or
 * NULL for FWD_DEVICE_NONE. */
const char* fwd_device_argv0(fwd_device dev);

/* Returns the app folder path for `dev` (FWD_SD_DIR or FWD_USB_DIR), or NULL. */
const char* fwd_device_dir(fwd_device dev);

/* Returns the .bak recovery path for `dev` (FWD_SD_BACKUP_PATH or
 * FWD_USB_BACKUP_PATH), or NULL for FWD_DEVICE_NONE. */
const char* fwd_device_backup_path(fwd_device dev);

/* Validates a 256-byte Wii DOL header against `file_size`:
 *   - header != NULL, header_len >= FWD_DOL_HEADER_SIZE
 *   - file_size in [FWD_DOL_HEADER_SIZE, FWD_DOL_MAX_BYTES]
 *   - every non-empty text/data section has offset >= 256, fits inside
 *     file_size, maps into Wii cached MEM1 [0x80003100, 0x81800000] or
 *     MEM2 [0x90000000, 0x94000000], and does not overlap any other section
 *   - at least one non-empty text section
 *   - optional BSS maps into MEM1 or MEM2 without overlapping any load section
 *   - entry point is 4-byte aligned and lies inside a loaded text section
 * Returns 1 if sane, 0 otherwise. */
int fwd_validate_dol_header(const unsigned char* header, size_t header_len,
							unsigned long file_size);

/* Pure filesystem helper: stats a regular file at `path` and reads its first
 * FWD_DOL_HEADER_SIZE bytes into `hdr_out`. Returns 1 on success, 0 on
 * missing/non-regular/short/oversized/unreadable file. */
int fwd_probe_file_header(const char* path,
						  unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
						  unsigned long* size_out);

/* Like fwd_probe_file_header(), also classifying the failure into *status_out
 * and retrying transient read errors once after fopen() succeeds. */
int fwd_probe_file_header_status(const char* path,
								 unsigned char hdr_out[FWD_DOL_HEADER_SIZE],
								 unsigned long* size_out,
								 fwd_slot_status* status_out);

/* Returns 1 iff `app_dir` contains both a regular `config_wii.json` file and
 * an `assets` directory (matching CavEX's storage_install_complete()). */
int fwd_check_install_complete_dir(const char* app_dir);

/* Read-only bounded scan under `root_dir` (e.g. "sd:" or a test temp dir) to
 * detect common extraction mistakes when boot.dol was not found at the
 * expected path (nested ZIP extract, renamed folder inside apps/, extracted
 * to root, or apps/cavex-recrafted/ missing boot.dol). Writes a friendly
 * path into `found_path` when returning != FWD_HINT_NONE. */
fwd_hint_kind fwd_detect_misplaced_install(const char* root_dir,
										   char* found_path,
										   size_t found_path_size);

/* Short human-readable label for a slot status (for diagnostics). */
const char* fwd_slot_status_text(fwd_slot_status status);

/* Formats a clear, player-friendly headline and one-line tip from `diag` and
 * an optional fallback reason (e.g. "ios_reload_failed"). Pure C99. */
void fwd_format_diag_summary(const fwd_diag* diag, const char* fallback_reason,
							 char* headline, size_t headline_size, char* tip,
							 size_t tip_size);

/* Selects the first header-valid (and accept_dol-approved, if set) DOL using
 * caller-supplied storage callbacks in strict two-pass order:
 *   1. FWD_SD_PATH         (USB is NOT mounted if complete & accepted)
 *   2. FWD_USB_PATH        (beats stale SD boot.dol.bak!)
 *   3. FWD_SD_BACKUP_PATH
 *   4. FWD_USB_BACKUP_PATH
 * When ops->is_install_complete is non-NULL, complete installs are searched
 * first (primaries then backups) before falling back to incomplete installs.
 * On success returns FWD_DEVICE_SD or FWD_DEVICE_USB, sets *path_out and
 * *size_out, and (when used_backup_out != NULL) sets *used_backup_out to 0
 * for primary boot.dol or 1 for boot.dol.bak. */
fwd_device fwd_find_game_with_ops(const fwd_storage_ops* ops,
								  const char** path_out,
								  unsigned long* size_out,
								  int* used_backup_out);

/* Mounts SD (and USB if SD primary is not accepted) and locates/stages the
 * game DOL in strict two-pass order. Mounted devices stay mounted until
 * fwd_release_devices(). */
fwd_device fwd_find_game(const char** path_out, unsigned long* size_out);
fwd_device fwd_find_game_with_accept(fwd_accept_dol_fn accept_dol,
									 void* accept_ctx, const char** path_out,
									 unsigned long* size_out);
fwd_device fwd_find_game_ex(fwd_accept_dol_fn accept_dol, void* accept_ctx,
							fwd_wait_progress_fn wait_cb, void* wait_ctx,
							fwd_diag* diag_out, const char** path_out,
							unsigned long* size_out, int* used_backup_out);

/* Wii-only live media-presence checks for hot-plug auto-retry on the error
 * screen (call fwd_release_devices() before exiting or reloading IOS). */
int fwd_wii_sd_inserted(void);
int fwd_wii_sd_was_present(void);
int fwd_wii_usb_inserted(void);

/* Reads exactly `size` bytes of `path` into `dst` (size <= FWD_DOL_MAX_BYTES),
 * retrying once on a transient read error. Returns 1 on success. */
int fwd_read_file(const char* path, void* dst, unsigned long size);

/* Unmounts everything fwd_find_game mounted and shuts both disc interfaces
 * down, so the launched game starts with no SD/USB IOS handles held by us
 * (same teardown as tools/wii_stage_server run_launch). Safe to call twice. */
void fwd_release_devices(void);

#endif
