/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * CavEX: ReCrafted Wii Menu forwarder (content 2 of the channel WAD).
 *
 * Loaded by the NAND boot stub (channel/nandloader). It searches and stages in
 * strict completeness-aware two-pass order via fwd_find_game_ex():
 *   Pass 1 (complete installs): sd:/apps/cavex-recrafted/boot.dol ->
 *                               usb:/apps/cavex-recrafted/boot.dol
 *   Pass 2 (complete recovery): sd:/apps/cavex-recrafted/boot.dol.bak ->
 *                               usb:/apps/cavex-recrafted/boot.dol.bak
 *   Pass 3 (incomplete fallback, if no complete install exists on either device)
 * and chainloads the first candidate that passes header validation, full read,
 * launch-context preparation, and MEM2 arena checks with argv[0] set to the
 * canonical boot.dol path on that device (argc 1).
 *
 * The chainload reuses the stage server's hardware-proven CWRUN1 loader
 * (tools/wii_stage_server/source/dol_runprep.c, dol_launch.c,
 * dol_loader_stub.S, pulled in by the Makefile; not copied). The arena
 * reservation, teardown and jump follow run_launch() in
 * tools/wii_stage_server/source/main.c.
 *
 * Fast success path (SD or USB < 2 s): no WPAD, no network, no video, IOS58
 * reload, stale STUBHAXX neutralized so quitting returns cleanly to Wii Menu.
 * Slow USB (> 2 s): minimal progress screen with early SD-insert & cancel check.
 * Error path: structured diagnosis + misplaced-install hint + hot-plug / GC A
 * retry + clean Power/Reset handling, then return to Wii Menu. Never jumps to 0.
 */
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <ogcsys.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "dol_launch.h"
#include "dol_runprep.h"
#include "fwd_argv.h"
#include "fwd_device.h"

#ifndef CVX_FWD_BUILD_ID
#error "CVX_FWD_BUILD_ID must be defined by the Makefile (CVXFWD_<git sha>)"
#endif

/* Exactly one copy in the binary; shown on the error screen. */
__attribute__((used)) static const char fwd_build_id[] = CVX_FWD_BUILD_ID;

#define FWD_ERROR_SECONDS 10u
#define FWD_RETRY_ERROR_SECONDS 15u
#define FWD_USB_SHOW_STATUS_MS 2000u
#define FWD_HOTPLUG_POLL_MS 1000u
#define FWD_UI_POLL_MS 100u
#define FWD_MAX_AUTO_RETRIES 2u
#define FWD_HBC_STUB_ADDR 0x80001800u
#define FWD_HBC_STUB_MAGIC_HI 0x53545542u /* "STUB" */
#define FWD_HBC_STUB_MAGIC_LO 0x48415858u /* "HAXX" */

#ifndef FWD_IOS_RELOAD
#define FWD_IOS_RELOAD 58
#endif
#if FWD_IOS_RELOAD != 58
#error "The forwarder must reload IOS58"
#endif

extern const unsigned char cw_dol_loader_stub_start[];
extern const unsigned char cw_dol_loader_stub_end[];

static volatile int s_power_requested;
static volatile int s_reset_requested;
static int s_video_inited;
static int s_console_ready;
static int s_pad_ready;
static GXRModeObj* s_rmode;
static void* s_xfb;

static void on_power_button(void) {
	s_power_requested = 1;
}

static void on_reset_button(u32 irq, void* ctx) {
	(void)irq;
	(void)ctx;
	s_reset_requested = 1;
}

typedef struct fwd_staged_launch {
	uintptr_t base;
	cw_dol_launch_context* ctx;
	size_t ctx_size;
	unsigned char* dol_image;
	unsigned long game_size;
	unsigned char* stub;
	size_t stub_size;
} fwd_staged_launch;

typedef struct fwd_stage_attempt {
	size_t stub_size;
	fwd_staged_launch staged;
	char reason[96];
} fwd_stage_attempt;

static void set_reason(char* reason, size_t reason_size, const char* msg) {
	if(reason && reason_size)
		snprintf(reason, reason_size, "%s", msg ? msg : "unknown");
}

static int align_up_size_checked(size_t value, size_t alignment, size_t* out) {
	if(!out || alignment == 0 || (alignment & (alignment - 1u)) != 0)
		return 0;
	if(value > (size_t)-1 - (alignment - 1u))
		return 0;
	*out = (value + alignment - 1u) & ~(alignment - 1u);
	return 1;
}

static int add_size_checked(size_t a, size_t b, size_t* out) {
	if(!out || a > (size_t)-1 - b)
		return 0;
	*out = a + b;
	return 1;
}

static uintptr_t align_down_uintptr(uintptr_t value, uintptr_t alignment) {
	return value & ~(alignment - 1u);
}

static uint32_t dol_be32(const unsigned char* p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		   ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* Reject any MEM2 section or BSS extending into IOS/Starlet reserved memory
 * above SYS_GetArena2Hi(). */
static int dol_mem2_within_arena(const unsigned char* dol_image,
								 uintptr_t arena_hi) {
	uint32_t hi = (uint32_t)arena_hi;
	for(unsigned i = 0; i < 18u; i++) {
		uint32_t addr = dol_be32(dol_image + 0x48u + i * 4u);
		uint32_t len = dol_be32(dol_image + 0x90u + i * 4u);
		if(len == 0u)
			continue;
		if(addr >= 0x90000000u && (addr >= hi || len > hi - addr))
			return 0;
	}
	uint32_t bss_addr = dol_be32(dol_image + 0xD8u);
	uint32_t bss_len = dol_be32(dol_image + 0xDCu);
	if(bss_len > 0u && bss_addr >= 0x90000000u &&
	   (bss_addr >= hi || bss_len > hi - bss_addr))
		return 0;
	return 1;
}

/* Video Interface Display Configuration Register. Writing 0 disables VI so
 * the next VIDEO_Init runs libogc's full reset instead of inheriting the
 * nandloader's half-configured video (wii-hardware-traps: banded picture
 * after a chainload). */
static void vi_disable(void) {
	*(vu16*)0xCC002002 = 0;
}

static void exit_to_wii_menu(void) __attribute__((noreturn));
static void exit_to_wii_menu(void) {
	fwd_release_devices();
	SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
	for(;;)
		usleep(100 * 1000);
}

static void power_off_wii(void) __attribute__((noreturn));
static void power_off_wii(void) {
	fwd_release_devices();
	SYS_ResetSystem(SYS_POWEROFF, 0, 0);
	for(;;)
		usleep(100 * 1000);
}

static void ensure_console(void) {
	if(s_console_ready)
		return;
	if(!s_video_inited) {
		vi_disable();
		VIDEO_Init();
		s_video_inited = 1;
	}
	if(!s_rmode)
		s_rmode = VIDEO_GetPreferredMode(NULL);
	if(!s_xfb) {
		void* raw_xfb = SYS_AllocateFramebuffer(s_rmode);
		if(!raw_xfb)
			exit_to_wii_menu();
		s_xfb = MEM_K0_TO_K1(raw_xfb);
	}
	console_init(s_xfb, 20, 20, s_rmode->fbWidth, s_rmode->xfbHeight,
				 s_rmode->fbWidth * VI_DISPLAY_PIX_SZ);
	VIDEO_Configure(s_rmode);
	VIDEO_SetNextFramebuffer(s_xfb);
	VIDEO_SetBlack(FALSE);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	if(s_rmode->viTVMode & VI_NON_INTERLACE)
		VIDEO_WaitVSync();
	s_console_ready = 1;
}

static void ensure_pad(void) {
	if(s_pad_ready)
		return;
	PAD_Init();
	s_pad_ready = 1;
}

static u32 pad_any_down(void) {
	PAD_ScanPads();
	u32 mask = 0;
	for(int ch = 0; ch < 4; ++ch)
		mask |= PAD_ButtonsDown(ch);
	return mask;
}

static void quiesce_console_before_launch(void) {
	if(!s_console_ready)
		return;
	VIDEO_SetPreRetraceCallback(NULL);
	VIDEO_SetPostRetraceCallback(NULL);
	VIDEO_SetBlack(TRUE);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	s_console_ready = 0;
}

/* Neutralize any stale Homebrew Channel reload stub ("STUBHAXX") left in
 * MEM1 from an earlier HBC session so exiting CavEX launched from the Wii
 * Menu channel always returns cleanly to the Wii Menu. */
static void clear_stale_hbc_stub(void) {
	vu32* stub = (vu32*)FWD_HBC_STUB_ADDR;
	if(stub[1] == FWD_HBC_STUB_MAGIC_HI && stub[2] == FWD_HBC_STUB_MAGIC_LO) {
		stub[0] = 0;
		stub[1] = 0;
		stub[2] = 0;
		DCFlushRange((void*)FWD_HBC_STUB_ADDR, 32);
	}
}

static void format_device_status(char* buf, size_t buf_size, int mounted,
								 int present_unmountable, int complete,
								 fwd_slot_status pri, fwd_slot_status bak) {
	if(!mounted) {
		snprintf(buf, buf_size, "%s",
				 present_unmountable ? "detected (not FAT32 / unreadable)"
									 : "not detected");
		return;
	}
	if(pri == FWD_SLOT_OK || bak == FWD_SLOT_OK) {
		snprintf(buf, buf_size, "ready");
		return;
	}
	if(pri != FWD_SLOT_NOT_CHECKED && pri != FWD_SLOT_MISSING) {
		snprintf(buf, buf_size, "boot.dol: %s", fwd_slot_status_text(pri));
		return;
	}
	if(bak != FWD_SLOT_NOT_CHECKED && bak != FWD_SLOT_MISSING) {
		snprintf(buf, buf_size, "boot.dol missing; boot.dol.bak: %s",
				 fwd_slot_status_text(bak));
		return;
	}
	if(!complete) {
		snprintf(buf, buf_size,
				 "mounted (apps/cavex-recrafted missing or incomplete)");
		return;
	}
	snprintf(buf, buf_size, "mounted (boot.dol not found)");
}

static void print_error_screen(const fwd_diag* diag, const char* detail,
							   int retryable, int allow_auto_retry) {
	char headline[128];
	char tip[160];
	fwd_format_diag_summary(diag, detail, headline, sizeof(headline), tip,
							sizeof(tip));

	printf("\x1b[2J\x1b[H\n\n");
	printf("  CavEX: ReCrafted\n");
	printf("  ------------------------------------------------------------\n\n");
	printf("  %s\n", headline);
	printf("  %s\n\n", tip);

	if(diag) {
		char sd_line[96];
		char usb_line[96];
		format_device_status(sd_line, sizeof(sd_line), diag->sd_mounted,
							 diag->sd_present_unmountable, diag->sd_complete,
							 diag->sd_primary, diag->sd_backup);
		format_device_status(usb_line, sizeof(usb_line), diag->usb_mounted, 0,
							 diag->usb_complete, diag->usb_primary,
							 diag->usb_backup);
		printf("  SD card:   %s\n", sd_line);
		printf("  USB drive: %s\n", usb_line);
		if(diag->hint_kind != FWD_HINT_NONE && diag->hint_path[0])
			printf("  Found:     %s\n", diag->hint_path);
	}
	if(detail && detail[0])
		printf("  Detail:    %s\n", detail);
	printf("  Forwarder: %s\n\n", fwd_build_id);

	if(retryable) {
		if(allow_auto_retry)
			printf("  Put in your SD card or USB drive and it tries again by "
				   "itself.\n");
		printf("  The Wii Remote does not work on this screen.\n");
		printf("  To leave now, press RESET on the Wii console.\n");
		printf("  GameCube controller: A = try again, B = Wii Menu.\n\n");
	}
	fflush(stdout);
}

static void fwd_fail(const char* reason) __attribute__((noreturn));
static void fwd_fail(const char* reason) {
	/* Re-register callbacks in case fwd_fail() was called after clearing them
	 * before IOS_ReloadIOS(). */
	SYS_SetPowerCallback(on_power_button);
	SYS_SetResetCallback(on_reset_button);
	fwd_release_devices();
	ensure_console();
	ensure_pad();
	(void)pad_any_down();
	print_error_screen(NULL, reason ? reason : "unknown", 0, 0);

	u64 start = gettime();
	unsigned last_rem = FWD_ERROR_SECONDS + 1u;
	for(;;) {
		if(s_power_requested)
			power_off_wii();
		if(s_reset_requested)
			exit_to_wii_menu();
		u32 pad = pad_any_down();
		if(pad & (PAD_BUTTON_B | PAD_BUTTON_START))
			exit_to_wii_menu();

		unsigned elapsed_ms = (unsigned)ticks_to_millisecs(
			diff_ticks(start, gettime()));
		if(elapsed_ms >= FWD_ERROR_SECONDS * 1000u)
			break;
		unsigned rem = FWD_ERROR_SECONDS - (elapsed_ms / 1000u);
		if(rem != last_rem) {
			last_rem = rem;
			printf("\r  Returning to the Wii Menu in %2u seconds...   ", rem);
			fflush(stdout);
		}
		usleep(FWD_UI_POLL_MS * 1000u);
	}

	exit_to_wii_menu();
}

/* Return codes from fwd_error_retry_screen(): 1 = manual retry (GC A),
 * 2 = automatic hot-plug retry, never returns on exit/power-off. */
static int fwd_error_retry_screen(const fwd_diag* diag, const char* detail,
								  int allow_auto_retry) {
	fwd_release_devices();
	ensure_console();
	ensure_pad();
	(void)pad_any_down(); /* drain any button press from before error screen */
	print_error_screen(diag, detail, 1, allow_auto_retry);

	/* Treat previously-mounted or physically-present media as already inserted
	 * so an unmountable SDXC card or slow USB drive does not trigger a false
	 * 0->1 hot-plug loop immediately after fwd_release_devices(). */
	int prev_sd
		= (diag && (diag->sd_mounted || diag->sd_present_unmountable)) ? 1 : 0;
	int prev_usb = (diag && diag->usb_mounted) ? 1 : 0;
	if(!prev_sd)
		prev_sd = fwd_wii_sd_inserted();
	if(!prev_usb)
		prev_usb = fwd_wii_usb_inserted();

	u64 start = gettime();
	unsigned last_probe_ms = 0;
	unsigned last_rem = FWD_RETRY_ERROR_SECONDS + 1u;

	for(;;) {
		if(s_power_requested)
			power_off_wii();
		if(s_reset_requested)
			exit_to_wii_menu();

		u32 pad = pad_any_down();
		if(pad & (PAD_BUTTON_B | PAD_BUTTON_START))
			exit_to_wii_menu();
		if(pad & PAD_BUTTON_A) {
			printf("\n\n  Retrying...\n");
			fflush(stdout);
			fwd_release_devices();
			return 1;
		}

		unsigned elapsed_ms = (unsigned)ticks_to_millisecs(
			diff_ticks(start, gettime()));
		if(allow_auto_retry && elapsed_ms >= last_probe_ms + FWD_HOTPLUG_POLL_MS) {
			last_probe_ms = elapsed_ms;
			int now_sd = fwd_wii_sd_inserted();
			int now_usb = fwd_wii_usb_inserted();
			if((!prev_sd && now_sd) || (!prev_usb && now_usb)) {
				printf("\n\n  Storage detected! Retrying...\n");
				fflush(stdout);
				fwd_release_devices();
				usleep(250 * 1000);
				return 2;
			}
			prev_sd = now_sd;
			prev_usb = now_usb;
		}

		if(elapsed_ms >= FWD_RETRY_ERROR_SECONDS * 1000u)
			break;
		unsigned rem = FWD_RETRY_ERROR_SECONDS - (elapsed_ms / 1000u);
		if(rem != last_rem) {
			last_rem = rem;
			printf("\r  Returning to the Wii Menu in %2u seconds...   ", rem);
			fflush(stdout);
		}
		usleep(FWD_UI_POLL_MS * 1000u);
	}

	exit_to_wii_menu();
}

typedef struct usb_wait_ui_state {
	unsigned last_sec;
	unsigned last_sd_probe_ms;
	int shown;
	int sd_init_done;
	int prev_sd;
	int allow_sd_interrupt;
	const fwd_diag* diag;
} usb_wait_ui_state;

static fwd_wait_action usb_wait_progress(void* ctx, unsigned elapsed_ms,
										 unsigned limit_ms, int sd_mounted) {
	usb_wait_ui_state* ui = (usb_wait_ui_state*)ctx;
	if(s_power_requested || s_reset_requested)
		return FWD_WAIT_CANCEL;

	/* Detect newly inserted SD card ONLY on a throttled 0->1 rising edge so an
	 * already-present non-FAT32 SDXC card never triggers an infinite loop or
	 * blocks USB boot. */
	if(ui && !sd_mounted && ui->allow_sd_interrupt) {
		if(!ui->sd_init_done) {
			ui->prev_sd = fwd_wii_sd_was_present();
			ui->last_sd_probe_ms = elapsed_ms;
			ui->sd_init_done = 1;
		} else if(elapsed_ms >= ui->last_sd_probe_ms + FWD_HOTPLUG_POLL_MS) {
			ui->last_sd_probe_ms = elapsed_ms;
			int now_sd = fwd_wii_sd_inserted();
			if(!ui->prev_sd && now_sd)
				return FWD_WAIT_SD_INSERTED;
			ui->prev_sd = now_sd;
		}
	}

	/* Keep fast boots (< 2 s) completely black with zero video init. */
	if(elapsed_ms < FWD_USB_SHOW_STATUS_MS)
		return FWD_WAIT_CONTINUE;

	ensure_console();
	ensure_pad();
	if(pad_any_down() & (PAD_BUTTON_B | PAD_BUTTON_START))
		return FWD_WAIT_CANCEL;

	unsigned sec = elapsed_ms / 1000u;
	unsigned limit_sec = (limit_ms + 999u) / 1000u;
	if(ui && (!ui->shown || sec != ui->last_sec)) {
		if(!ui->shown) {
			printf("\x1b[2J\x1b[H\n\n\n  CavEX: ReCrafted\n\n");
			if(sd_mounted && ui->diag && !ui->diag->sd_complete) {
				printf("  Checking USB drive for a complete install...\n");
			} else if(sd_mounted) {
				printf("  Checking USB drive before recovery...\n");
			} else {
				printf("  Looking for USB drive (port 0 - outer/bottom) or "
					   "SD card...\n");
			}
			printf("  The Wii Remote does not work on this screen.\n");
			printf("  To stop waiting, press RESET on the Wii console\n");
			printf("  (or B on a GameCube controller).\n\n");
			ui->shown = 1;
		}
		ui->last_sec = sec;
		printf("\r  Waiting for USB drive... (%2us / %us)   ", sec, limit_sec);
		fflush(stdout);
	}
	return FWD_WAIT_CONTINUE;
}

static int stage_dol_in_arena2(const char* file_path, const char* argv0,
							   unsigned long game_size, size_t stub_size,
							   fwd_staged_launch* out, char* reason,
							   size_t reason_size) {
	if(reason && reason_size)
		reason[0] = '\0';
	if(game_size < CW_DOL_HEADER_SIZE) {
		set_reason(reason, reason_size, "dol_too_small");
		return 0;
	}
	if(game_size > FWD_DOL_MAX_BYTES) {
		set_reason(reason, reason_size, "dol_too_large");
		return 0;
	}

	/* MEM2 arena-top reservation, as in stage server run_launch():
	 * [ctx][dol image][loader stub][stack] */
	size_t ctx_size = 0;
	size_t dol_size = 0;
	size_t stub_aligned = 0;
	size_t stack_size = 0;
	size_t total = 0;
	size_t tmp = 0;
	if(!align_up_size_checked(sizeof(cw_dol_launch_context), 32u,
							  &ctx_size) ||
	   !align_up_size_checked((size_t)game_size, 32u, &dol_size) ||
	   !align_up_size_checked(stub_size, 32u, &stub_aligned) ||
	   !align_up_size_checked(CW_DOL_LAUNCH_STACK_BYTES, 32u, &stack_size) ||
	   !add_size_checked(ctx_size, dol_size, &tmp) ||
	   !add_size_checked(tmp, stub_aligned, &tmp) ||
	   !add_size_checked(tmp, stack_size, &total)) {
		set_reason(reason, reason_size, "launch_storage_overflow");
		return 0;
	}

	uintptr_t arena_lo = (uintptr_t)SYS_GetArena2Lo();
	uintptr_t arena_hi = (uintptr_t)SYS_GetArena2Hi();
	if(arena_hi <= arena_lo || total > (size_t)(arena_hi - arena_lo)) {
		set_reason(reason, reason_size, "arena2_no_space");
		return 0;
	}
	uintptr_t base = align_down_uintptr(arena_hi - total, 32u);
	if(base < arena_lo) {
		set_reason(reason, reason_size, "arena2_no_space");
		return 0;
	}

	cw_dol_launch_context* ctx = (cw_dol_launch_context*)base;
	unsigned char* dol_image = (unsigned char*)(base + ctx_size);
	unsigned char* stub = dol_image + dol_size;
	uintptr_t stack_top = align_down_uintptr(
		base + ctx_size + dol_size + stub_aligned + stack_size, 16u);

	if(!fwd_read_file(file_path, dol_image, game_size)) {
		set_reason(reason, reason_size, "dol_image_read_failed");
		return 0;
	}

	/* Re-validate loaded DOL image (closes TOCTOU between probe and read) and
	 * reject any MEM2 segment extending into IOS-reserved memory >= arena_hi. */
	if(!fwd_validate_dol_header(dol_image, (size_t)game_size, game_size) ||
	   !dol_mem2_within_arena(dol_image, arena_hi)) {
		set_reason(reason, reason_size, "dol_header_invalid");
		return 0;
	}

	if(!fwd_prepare_argv0_context(dol_image, game_size, argv0,
								  (uint32_t)(uintptr_t)dol_image,
								  (uint32_t)stack_top, ctx, reason,
								  reason_size)) {
		if(!reason || !reason_size || !reason[0])
			set_reason(reason, reason_size, "launch_context_invalid");
		return 0;
	}
	if(total > 0xffffffffu ||
	   !cw_dol_launch_reserved_range_is_safe(ctx, (uint32_t)base,
											 (uint32_t)total, reason,
											 reason_size)) {
		if(!reason || !reason_size || !reason[0])
			set_reason(reason, reason_size, "launch_storage_invalid");
		return 0;
	}

	out->base = base;
	out->ctx = ctx;
	out->ctx_size = ctx_size;
	out->dol_image = dol_image;
	out->game_size = game_size;
	out->stub = stub;
	out->stub_size = stub_size;
	return 1;
}

static int accept_stage_candidate(void* ctx, fwd_device dev, const char* path,
								  unsigned long size) {
	fwd_stage_attempt* attempt = (fwd_stage_attempt*)ctx;
	const char* argv0 = fwd_device_argv0(dev);
	if(!attempt || !argv0)
		return 0;
	return stage_dol_in_arena2(path, argv0, size, attempt->stub_size,
							   &attempt->staged, attempt->reason,
							   sizeof(attempt->reason));
}

int main(void) {
	SYS_SetPowerCallback(on_power_button);
	SYS_SetResetCallback(on_reset_button);

	uintptr_t stub_start = (uintptr_t)cw_dol_loader_stub_start;
	uintptr_t stub_end = (uintptr_t)cw_dol_loader_stub_end;
	if(stub_end <= stub_start)
		fwd_fail("invalid_loader_stub");

	fwd_stage_attempt attempt;
	fwd_diag diag;
	const char* game_path = NULL;
	unsigned long game_size = 0;
	unsigned auto_retries = 0;

	for(;;) {
		memset(&attempt, 0, sizeof(attempt));
		memset(&diag, 0, sizeof(diag));
		attempt.stub_size = (size_t)(stub_end - stub_start);

		usb_wait_ui_state wait_ui;
		memset(&wait_ui, 0, sizeof(wait_ui));
		wait_ui.allow_sd_interrupt = (auto_retries < FWD_MAX_AUTO_RETRIES);
		wait_ui.diag = &diag;

		game_path = NULL;
		game_size = 0;
		int used_backup = 0;
		fwd_device dev = fwd_find_game_ex(
			accept_stage_candidate, &attempt, usb_wait_progress, &wait_ui,
			&diag, &game_path, &game_size, &used_backup);
		(void)used_backup;

		/* Honor Power/Reset BEFORE launching or retrying. */
		if(s_power_requested)
			power_off_wii();
		if(s_reset_requested)
			exit_to_wii_menu();

		if(dev != FWD_DEVICE_NONE && game_path)
			break;

		if(diag.sd_inserted_during_wait && auto_retries < FWD_MAX_AUTO_RETRIES) {
			auto_retries++;
			fwd_release_devices();
			usleep(200 * 1000);
			continue;
		}
		if(diag.usb_wait_aborted)
			exit_to_wii_menu();

		int retry_mode = fwd_error_retry_screen(
			&diag, attempt.reason, auto_retries < FWD_MAX_AUTO_RETRIES);
		if(retry_mode == 1)
			auto_retries = 0; /* manual GC A retry resets auto-retry budget */
		else if(retry_mode == 2)
			auto_retries++;
		else
			exit_to_wii_menu();
	}

	uintptr_t base = attempt.staged.base;
	cw_dol_launch_context* ctx = attempt.staged.ctx;
	unsigned char* stub = attempt.staged.stub;

	memcpy(stub, cw_dol_loader_stub_start, attempt.staged.stub_size);
	DCFlushRange(ctx, attempt.staged.ctx_size);
	DCFlushRange(attempt.staged.dol_image, attempt.staged.game_size);
	DCFlushRange(stub, attempt.staged.stub_size);
	ICInvalidateRange(stub, attempt.staged.stub_size);

	if(s_power_requested)
		power_off_wii();
	if(s_reset_requested)
		exit_to_wii_menu();

	clear_stale_hbc_stub();
	quiesce_console_before_launch();
	SYS_SetPowerCallback(NULL);
	SYS_SetResetCallback(NULL);

	/* Everything the jump needs is resident in MEM2; release SD/USB so the
	 * game's own fatInitDefault finds no handles held by us. */
	fwd_release_devices();
	/* IPC and the libogc heaps are still live here, before the arena hand-off. */
	if(IOS_ReloadIOS(FWD_IOS_RELOAD) < 0)
		fwd_fail("ios_reload_failed");
	vi_disable();
	SYS_SetArena2Hi((void*)base);

	void (*entry)(cw_dol_launch_context*) =
		(void (*)(cw_dol_launch_context*))stub;
	entry(ctx);
	for(;;)
		;
}
