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

#include "wii_self_restart.h"

#include <stdio.h>
#include <string.h>

#if defined(CAVEWII_SELF_RESTART_TEST) || (defined(PLATFORM_WII) && defined(GEKKO))
#include "dol_launch.h"
#endif

#if defined(PLATFORM_WII) && defined(GEKKO)
#include <fat.h>
#include <gccore.h>
#include <network.h>
#include <ogc/audio.h>
#include <ogc/cache.h>
#include <ogc/es.h>
#include <ogc/gx.h>
#include <ogc/ios.h>
#include <ogc/system.h>
#include <ogc/usbstorage.h>
#include <ogc/video.h>
#include <sdcard/wiisd_io.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cw_canary.h"
#include "gfx.h"
#include "mem2.h"

#define WII_SELF_RESTART_IOS_RELOAD 58
#define WII_IOS58_TITLE_ID 0x000000010000003AULL
#define WII_HBC_STUB_ADDR 0x80001800u

extern int fileno(FILE*);
extern const unsigned char cw_dol_loader_stub_start[];
extern const unsigned char cw_dol_loader_stub_end[];
#endif

#define WII_ARGV0_MAX_BYTES 64u

static bool add_size_checked(size_t a, size_t b, size_t* out) {
	if(b > (size_t)-1 - a)
		return false;
	*out = a + b;
	return true;
}

static bool align_up_size_checked(size_t value, size_t align, size_t* out) {
	size_t add = align - 1u;
	if(value > (size_t)-1 - add)
		return false;
	*out = (value + add) & ~(align - 1u);
	return true;
}

static uintptr_t align_down_uintptr(uintptr_t value, uintptr_t align) {
	return value & ~(align - 1u);
}

static uint32_t read_be32(const uint8_t* p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
		| ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

bool wii_self_restart_supported(void) {
#if defined(PLATFORM_WII)
	return true;
#else
	return false;
#endif
}

bool wii_self_restart_build_paths(const char* home_dir, char* dol_path_out,
								  size_t dol_path_cap, char* args_text_out,
								  size_t args_text_cap) {
	if(!home_dir || !home_dir[0] || !dol_path_out || dol_path_cap == 0
	   || !args_text_out || args_text_cap == 0)
		return false;

	size_t prefix_len = 0;
	if(strncmp(home_dir, "sd:/", 4) == 0)
		prefix_len = 4u;
	else if(strncmp(home_dir, "usb:/", 5) == 0)
		prefix_len = 5u;
	else
		return false;

	size_t hlen = strlen(home_dir);
	while(hlen > 0 && home_dir[hlen - 1u] == '/')
		hlen--;
	if(hlen <= prefix_len)
		return false;

	for(size_t i = 0; i < hlen; i++) {
		unsigned char ch = (unsigned char)home_dir[i];
		if(ch <= 0x20u || ch == 0x7Fu || ch == '\\')
			return false;
		if(ch == '.' && i + 1u < hlen && home_dir[i + 1u] == '.')
			return false;
	}

	int dn = snprintf(dol_path_out, dol_path_cap, "%.*s/boot.dol", (int)hlen,
					  home_dir);
	if(dn <= 0 || (size_t)dn >= dol_path_cap
	   || (size_t)dn > WII_ARGV0_MAX_BYTES)
		return false;

	int an = snprintf(args_text_out, args_text_cap, "argv0=%s\n", dol_path_out);
	if(an <= 0 || (size_t)an >= args_text_cap)
		return false;

	return true;
}

bool wii_self_restart_compute_layout(uintptr_t region_base, size_t region_size,
									 size_t ctx_raw_size, size_t game_size,
									 size_t stub_size,
									 struct wii_self_restart_layout* out) {
	if(!out)
		return false;
	memset(out, 0, sizeof(*out));
	if(region_base == 0 || region_size == 0 || ctx_raw_size == 0
	   || game_size < WII_SELF_RESTART_MIN_DOL_BYTES
	   || game_size > WII_SELF_RESTART_MAX_DOL_BYTES || stub_size == 0)
		return false;

	size_t ctx_size = 0;
	size_t dol_size = 0;
	size_t stub_aligned = 0;
	size_t stack_size = 0;
	size_t tmp = 0;
	size_t total = 0;
	if(!align_up_size_checked(ctx_raw_size, 32u, &ctx_size)
	   || !align_up_size_checked(game_size, 32u, &dol_size)
	   || !align_up_size_checked(stub_size, 32u, &stub_aligned)
	   || !align_up_size_checked(WII_SELF_RESTART_STACK_BYTES, 32u, &stack_size)
	   || !add_size_checked(ctx_size, dol_size, &tmp)
	   || !add_size_checked(tmp, stub_aligned, &tmp)
	   || !add_size_checked(tmp, stack_size, &total))
		return false;

	if(region_size > (size_t)((uintptr_t)-1 - region_base))
		return false;
	uintptr_t region_hi = region_base + region_size;
	if(total > region_size)
		return false;

	uintptr_t base = align_down_uintptr(region_hi - total, 32u);
	if(base < region_base)
		return false;

	out->base = base;
	out->ctx_size = ctx_size;
	out->dol_size = dol_size;
	out->stub_aligned = stub_aligned;
	out->stack_size = stack_size;
	out->total = total;
	out->dol_addr = base + ctx_size;
	out->stub_addr = out->dol_addr + dol_size;
	out->stack_top = align_down_uintptr(out->stub_addr + stub_aligned
											+ stack_size,
										16u);
	return true;
}

static bool dol_range_in_wii_bank(uint32_t addr, uint32_t len, uint32_t hi) {
	if(len == 0u)
		return true;
	/* MEM1 usable region [0x80003100, 0x81800000]: never allow overwriting
	 * Wii exception vectors / OS low-mem globals below 0x80003100 or spanning
	 * across the unmapped [0x81800000, 0x90000000) hole. */
	if(addr >= 0x80003100u && addr < 0x81800000u)
		return len <= 0x81800000u - addr;
	/* MEM2 usable region [0x90000000, hi]: strictly below IOS/Starlet top. */
	if(addr >= 0x90000000u && addr < hi)
		return len <= hi - addr;
	return false;
}

bool wii_self_restart_dol_mem2_safe(const uint8_t* header, size_t header_len,
									uintptr_t arena2_hi) {
	if(!header || header_len < WII_SELF_RESTART_MIN_DOL_BYTES
	   || arena2_hi <= 0x90000000u || arena2_hi > 0x94000000u)
		return false;
	uint32_t hi = (uint32_t)arena2_hi;
	uint32_t range_start[18];
	uint32_t range_end[18];
	unsigned range_count = 0;
	for(unsigned i = 0; i < 18u; i++) {
		uint32_t addr = read_be32(header + 0x48u + i * 4u);
		uint32_t len = read_be32(header + 0x90u + i * 4u);
		if(!dol_range_in_wii_bank(addr, len, hi))
			return false;
		if(len > 0u) {
			uint32_t end = addr + len;
			for(unsigned r = 0; r < range_count; r++) {
				if(addr < range_end[r] && range_start[r] < end)
					return false;
			}
			range_start[range_count] = addr;
			range_end[range_count] = end;
			range_count++;
		}
	}
	uint32_t bss_addr = read_be32(header + 0xD8u);
	uint32_t bss_len = read_be32(header + 0xDCu);
	if(!dol_range_in_wii_bank(bss_addr, bss_len, hi))
		return false;
	if(bss_len > 0u) {
		uint32_t bss_end = bss_addr + bss_len;
		for(unsigned r = 0; r < range_count; r++) {
			if(bss_addr < range_end[r] && range_start[r] < bss_end)
				return false;
		}
	}
	uint32_t entry = read_be32(header + 0xE0u);
	if((entry & 3u) != 0u || !dol_range_in_wii_bank(entry, 4u, hi))
		return false;
	return true;
}

bool wii_self_restart_hbc_stub_present(const uint32_t words[3]) {
	if(!words)
		return false;
	/* PPC unconditional branch opcode (bits 0..5 == 18 -> 0x48000000) +
	 * Homebrew Channel reload stub magic "STUBHAXX" at 0x80001804..0x8000180B. */
	return (words[0] & 0xFC000000u) == 0x48000000u
		&& words[1] == 0x53545542u && words[2] == 0x48415858u;
}

#if defined(CAVEWII_SELF_RESTART_TEST) || (defined(PLATFORM_WII) && defined(GEKKO))
#define WII_RESTART_PROBE_TOKEN "upd"

bool wii_self_restart_prepare_context(const uint8_t* dol_image,
									  size_t game_size, const char* dol_path,
									  uint32_t dol_addr, uint32_t stack_top,
									  struct cw_dol_launch_context* ctx,
									  char* reason, size_t reason_size) {
	if(reason && reason_size)
		reason[0] = '\0';
	if(!dol_image || !dol_path || !ctx || game_size < CW_DOL_HEADER_SIZE) {
		if(reason && reason_size)
			snprintf(reason, reason_size, "bad_argument");
		return false;
	}
	size_t argv0_len = strlen(dol_path);
	if(argv0_len == 0 || argv0_len > CW_RUN_ARGV0_MAX_BYTES) {
		if(reason && reason_size)
			snprintf(reason, reason_size, "argv0_length");
		return false;
	}
	/* dol_runprep requires at least one arg token; supply a probe token and
	 * trim back to HBC's exact argv0-only "<argv0>\0\0", argc=1 form (same
	 * proven pattern as channel/forwarder/source/fwd_argv.c). */
	char probe[sizeof("argv0=") + CW_RUN_ARGV0_MAX_BYTES
			   + sizeof(WII_RESTART_PROBE_TOKEN) + 2u];
	int probe_len = snprintf(probe, sizeof(probe), "argv0=%s\n%s", dol_path,
							 WII_RESTART_PROBE_TOKEN);
	if(probe_len <= 0 || (size_t)probe_len >= sizeof(probe)) {
		if(reason && reason_size)
			snprintf(reason, reason_size, "probe_overflow");
		return false;
	}
	if(!cw_dol_prepare_launch_context(
		   dol_image, (unsigned long)game_size, probe, (size_t)probe_len,
		   dol_addr, stack_top, ctx, reason, reason_size))
		return false;

	size_t probe_cmd_bytes
		= argv0_len + 1u + sizeof(WII_RESTART_PROBE_TOKEN) + 1u;
	if(ctx->argv_argc != 2u || ctx->command_line_bytes != probe_cmd_bytes
	   || memcmp(ctx->command_line, dol_path, argv0_len + 1u) != 0
	   || memcmp(ctx->command_line + argv0_len + 1u, WII_RESTART_PROBE_TOKEN,
				 sizeof(WII_RESTART_PROBE_TOKEN))
		   != 0
	   || ctx->command_line[probe_cmd_bytes - 1u] != '\0') {
		memset(ctx, 0, sizeof(*ctx));
		if(reason && reason_size)
			snprintf(reason, reason_size, "context_shape_drift");
		return false;
	}
	memset(ctx->command_line + argv0_len + 1u, 0,
		   sizeof(ctx->command_line) - (argv0_len + 1u));
	ctx->command_line_bytes = (uint32_t)(argv0_len + 2u);
	ctx->argv_argc = 1u;
	return true;
}
#endif

#if defined(PLATFORM_WII) && defined(GEKKO)
static bool read_exact_file(const char* path, uint8_t* dst, size_t expected) {
	FILE* fp = fopen(path, "rb");
	if(!fp)
		return false;
	size_t off = 0;
	while(off < expected) {
		size_t chunk = expected - off;
		if(chunk > 65536u)
			chunk = 65536u;
		size_t got = fread(dst + off, 1u, chunk, fp);
		if(got == 0) {
			fclose(fp);
			return false;
		}
		off += got;
	}
	/* Ensure file did not grow past expected size between stat and read. */
	uint8_t extra = 0;
	bool has_extra = (fread(&extra, 1u, 1u, fp) != 0);
	fclose(fp);
	return !has_extra;
}

static void vi_disable(void) {
	*(vu16*)0xCC002002 = 0;
}

static void __attribute__((noreturn)) wii_self_restart_emergency_exit(void) {
	const volatile uint32_t* hbc
		= (const volatile uint32_t*)(uintptr_t)WII_HBC_STUB_ADDR;
	uint32_t words[3] = {hbc[0], hbc[1], hbc[2]};
	if(wii_self_restart_hbc_stub_present(words)) {
		SYS_ResetSystem(SYS_SHUTDOWN, 0, 0);
		vi_disable();
		__extension__ void (*reload)(void)
			= (void (*)(void))(uintptr_t)WII_HBC_STUB_ADDR;
		reload();
	}
	SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
	for(;;)
		;
}

static void restart_trace_write(const char* path, bool reset, const char* fmt,
								...) {
	if(CW_SD_TRACE_OFF() || !path || !path[0])
		return;
	FILE* fp = fopen(path, reset ? "wb" : "ab");
	if(!fp)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(fp, fmt, ap);
	va_end(ap);
	fputc('\n', fp);
	fflush(fp);
	int fd = fileno(fp);
	if(fd >= 0)
		(void)fsync(fd);
	fclose(fp);
}

bool wii_self_restart_exec(const char* home_dir) {
	uintptr_t stub_start = (uintptr_t)cw_dol_loader_stub_start;
	uintptr_t stub_end = (uintptr_t)cw_dol_loader_stub_end;
	if(stub_end <= stub_start) {
		fprintf(stderr, "[self-restart] invalid loader stub\n");
		return false;
	}
	size_t stub_size = (size_t)(stub_end - stub_start);

	char dol_path[128];
	char unused_args[128];
	if(!wii_self_restart_build_paths(home_dir, dol_path, sizeof(dol_path),
									 unused_args, sizeof(unused_args))) {
		fprintf(stderr, "[self-restart] invalid home_dir\n");
		return false;
	}

	char trace_path[160] = {0};
	const char* slash = strrchr(dol_path, '/');
	if(slash && (size_t)(slash - dol_path) < sizeof(trace_path) - 24u) {
		snprintf(trace_path, sizeof(trace_path), "%.*s/cw_restart_trace.txt",
				 (int)(slash - dol_path), dol_path);
	}
	restart_trace_write(trace_path, true, "step=begin dol=%s", dol_path);

	/* Pre-PONR IOS58 availability check: if the console is not already on
	 * IOS58 and IOS58 is not installed in NAND, abort cleanly BEFORE
	 * unmounting FAT/VI so main() returns normally to HBC. */
	if(IOS_GetVersion() != WII_SELF_RESTART_IOS_RELOAD) {
		u32 ios58_tmd_size = 0;
		if(ES_GetStoredTMDSize(WII_IOS58_TITLE_ID, &ios58_tmd_size) < 0
		   || ios58_tmd_size == 0u) {
			restart_trace_write(trace_path, false, "step=fail_no_ios58");
			fprintf(stderr, "[self-restart] IOS58 not installed\n");
			return false;
		}
	}

	struct stat st;
	if(stat(dol_path, &st) != 0 || !S_ISREG(st.st_mode)
	   || st.st_size < (off_t)WII_SELF_RESTART_MIN_DOL_BYTES
	   || st.st_size > (off_t)WII_SELF_RESTART_MAX_DOL_BYTES) {
		restart_trace_write(trace_path, false, "step=fail_stat");
		fprintf(stderr, "[self-restart] boot.dol missing or invalid size\n");
		return false;
	}
	size_t game_size = (size_t)st.st_size;

	/* Drain any in-flight GPU frame (bounded, with GX_AbortFrame recovery)
	 * BEFORE writing into mem2_base, which holds GX textures/display lists.
	 * Non-destructive: if staging fails below, main() still returns cleanly
	 * to HBC. */
	gfx_wait_idle();

	/* Prefer CavEX's idle 38.5 MiB MEM2 carve (strictly below Arena2Lo, so
	 * stdio/fatUnmount/IOS_ReloadIOS never touch our staged image); fall back
	 * to [Arena2Lo, Arena2Hi) if the carve was never initialized. */
	void* region_ptr = NULL;
	size_t region_size = 0;
	bool from_arena2 = false;
	uintptr_t orig_arena2_hi = (uintptr_t)SYS_GetArena2Hi();
	if(!mem2_relaunch_buffer(&region_ptr, &region_size) || !region_ptr
	   || region_size == 0) {
		uintptr_t lo = (uintptr_t)SYS_GetArena2Lo();
		if(orig_arena2_hi <= lo) {
			restart_trace_write(trace_path, false, "step=fail_no_region");
			fprintf(stderr, "[self-restart] no MEM2 staging region\n");
			return false;
		}
		region_ptr = (void*)lo;
		region_size = (size_t)(orig_arena2_hi - lo);
		from_arena2 = true;
	}

	struct wii_self_restart_layout layout;
	if(!wii_self_restart_compute_layout(
		   (uintptr_t)region_ptr, region_size, sizeof(cw_dol_launch_context),
		   game_size, stub_size, &layout)) {
		restart_trace_write(trace_path, false, "step=fail_layout");
		fprintf(stderr, "[self-restart] MEM2 staging region too small\n");
		return false;
	}

	/* Fence [layout.base, orig_arena2_hi) against _sbrk_r BEFORE any stdio/FAT
	 * calls when staging in Arena2; restored on every pre-PONR error exit. */
	if(from_arena2)
		SYS_SetArena2Hi((void*)layout.base);

	uint8_t* dol_image = (uint8_t*)layout.dol_addr;
	if(!read_exact_file(dol_path, dol_image, game_size)) {
		if(from_arena2)
			SYS_SetArena2Hi((void*)orig_arena2_hi);
		restart_trace_write(trace_path, false, "step=fail_read");
		fprintf(stderr, "[self-restart] failed to read %s\n", dol_path);
		return false;
	}

	if(!wii_self_restart_dol_mem2_safe(dol_image, game_size, orig_arena2_hi)) {
		if(from_arena2)
			SYS_SetArena2Hi((void*)orig_arena2_hi);
		restart_trace_write(trace_path, false, "step=fail_bank");
		fprintf(stderr, "[self-restart] DOL header failed Wii bank checks\n");
		return false;
	}

	cw_dol_launch_context* ctx = (cw_dol_launch_context*)layout.base;
	char reason[96] = {0};
	if(!wii_self_restart_prepare_context(
		   dol_image, game_size, dol_path, (uint32_t)layout.dol_addr,
		   (uint32_t)layout.stack_top, ctx, reason, sizeof(reason))) {
		if(from_arena2)
			SYS_SetArena2Hi((void*)orig_arena2_hi);
		restart_trace_write(trace_path, false, "step=fail_ctx reason=%s",
							reason);
		fprintf(stderr, "[self-restart] launch context failed: %s\n", reason);
		return false;
	}
	if(layout.total > 0xFFFFFFFFu
	   || !cw_dol_launch_reserved_range_is_safe(ctx, (uint32_t)layout.base,
												(uint32_t)layout.total, reason,
												sizeof(reason))) {
		if(from_arena2)
			SYS_SetArena2Hi((void*)orig_arena2_hi);
		restart_trace_write(trace_path, false, "step=fail_range reason=%s",
							reason);
		fprintf(stderr, "[self-restart] reserved range unsafe: %s\n", reason);
		return false;
	}

	/* ---- Point of no return: everything validated & resident in MEM2 ---- */
	restart_trace_write(trace_path, false,
						"step=staged base=0x%08lx total=%lu dol=%lu from_a2=%d a2hi=0x%08lx",
						(unsigned long)layout.base, (unsigned long)layout.total,
						(unsigned long)game_size, from_arena2 ? 1 : 0,
						(unsigned long)orig_arena2_hi);

	/* Quiesce GPU, detach BOTH VI retrace callbacks (copy_buffers +
	 * service_observer_vi live in old MEM1 code), and halt AI audio DMA
	 * immediately (avoid AESND_Reset(), which spins forever on __aesnddspinit
	 * after AUDIO_StopDMA() if DSP microcode does not reply; SYS_SHUTDOWN
	 * below performs the hardware-bounded DSP halt/reset at 0xCC00500A). */
	GX_AbortFrame();
	VIDEO_SetPreRetraceCallback(NULL);
	VIDEO_SetPostRetraceCallback(NULL);
	VIDEO_SetBlack(TRUE);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	AUDIO_StopDMA();
	AUDIO_RegisterDMACallback(NULL);
	restart_trace_write(trace_path, false, "step=gx_vi_audio_stopped");

	/* Release network, FAT, SD, and USB-storage handles cleanly before reload
	 * (matches channel/forwarder/source/fwd_device.c:364-378). Deliberately
	 * do NOT call USB_Deinitialize(): on real Wii with active USB-LAN / OH1
	 * Bluetooth handles, IOS_Ioctl(ven_host, USBV5_IOCTL_SHUTDOWN) hangs or
	 * races with pending __usbv0_messageCB replies; IOS_ReloadIOS(58) below
	 * resets Starlet's entire USB/EHCI/OHCI stack cleanly in hardware. */
	net_deinit();
	restart_trace_write(trace_path, false, "step=before_fat_unmount");
	fatUnmount("sd:/");
	fatUnmount("usb:/");
	__io_wiisd.shutdown();
	__io_usbstorage.shutdown();

	/* Copy the loader stub and flush the entire staged MEM2 payload AFTER the
	 * final stdio/FAT/storage call, immediately before IOS_ReloadIOS(58), so
	 * zero libc/FAT code runs between DCFlushRange and IOS reload. */
	uint8_t* stub = (uint8_t*)layout.stub_addr;
	memcpy(stub, cw_dol_loader_stub_start, stub_size);
	DCFlushRange(ctx, layout.ctx_size);
	DCFlushRange(dol_image, layout.dol_size);
	DCFlushRange(stub, layout.stub_aligned);
	ICInvalidateRange(stub, layout.stub_aligned);

	/* Reload IOS58 cleanly and verify our staged MEM2 region survived intact
	 * below the post-reload IOS ceiling (0xC0003128) and original Arena2Hi. */
	s32 ios_rc = IOS_ReloadIOS(WII_SELF_RESTART_IOS_RELOAD);
	s32 ios_ver = IOS_GetVersion();
	uintptr_t ios_hi = (uintptr_t)(*(volatile uint32_t*)0xC0003128);
	uintptr_t staged_end = layout.base + layout.total;
	if(ios_rc < 0 || ios_ver != WII_SELF_RESTART_IOS_RELOAD
	   || staged_end > orig_arena2_hi
	   || (ios_hi >= 0x90000000u && staged_end > ios_hi)) {
		wii_self_restart_emergency_exit();
	}
	DCInvalidateRange(ctx, layout.ctx_size);
	DCInvalidateRange(dol_image, layout.dol_size);
	DCInvalidateRange(stub, layout.stub_aligned);
	ICInvalidateRange(stub, layout.stub_aligned);
	if(ctx->magic != CW_DOL_LAUNCH_CONTEXT_MAGIC
	   || memcmp(stub, cw_dol_loader_stub_start, stub_size) != 0) {
		wii_self_restart_emergency_exit();
	}

	/* Full libogc subsystem shutdown: __dsp_shutdown (hardware DSP reset at
	 * 0xCC00500A), __call_resetfuncs (__gx_onreset, __pad_onreset,
	 * __mem_onreset), __IOS_ShutdownSubsystems (__STM_Close + __ES_Close
	 * closing the async eventhook IOS_ReloadIOS just reopened),
	 * __irq_shutdown (MSR[EE]=0), LCDisable, and OS low-mem clear. Returns
	 * cleanly with IRQs disabled. */
	SYS_ResetSystem(SYS_SHUTDOWN, 0, 0);
	vi_disable();

	__extension__ void (*entry)(cw_dol_launch_context*)
		= (void (*)(cw_dol_launch_context*))layout.stub_addr;
	entry(ctx);
	for(;;)
		;
}
#else
bool wii_self_restart_exec(const char* home_dir) {
	(void)home_dir;
	return false;
}
#endif
