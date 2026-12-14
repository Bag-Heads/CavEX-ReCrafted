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

/* Wii post-update self-restart via the repo's hardware-proven MEM2 DOL
 * chainloader (tools/wii_stage_server/source/{dol_runprep,dol_launch,
 * dol_loader_stub.S}, shared with channel/forwarder/source/main.c).
 *
 * Called ONLY at the literal end of main() AFTER CavEX's threads and input
 * (server, mesher, audio worker, network bring-up, telemetry, WPAD, watchdog)
 * have cleanly shut down. wii_self_restart_exec() itself drains GX via
 * bounded gfx_wait_idle() before touching the idle 38.5 MiB MEM2 carve, and
 * at the point of no return detaches both VI retrace callbacks, halts AI audio
 * DMA (AUDIO_StopDMA), tears down net/FAT/SD/USB-storage (without calling
 * USB_Deinitialize(), which hangs/races on active OH1/USB-LAN handles),
 * flushes the staged MEM2 image, reloads IOS58, verifies post-reload MEM2
 * bounds and stub integrity, runs SYS_ResetSystem(SYS_SHUTDOWN, 0, 0)
 * (hardware DSP reset, GX/PAD/MEM reset hooks, __IOS_ShutdownSubsystems,
 * MSR[EE]=0, LCDisable, OS low-mem clear), disables VI, and jumps to
 * cw_dol_loader_stub.
 *
 * All validation and disk I/O run BEFORE releasing FAT/IOS/VI; any failure
 * returns false so main() exits cleanly back to the Homebrew Channel. */

#ifndef PLATFORM_WII_SELF_RESTART_H
#define PLATFORM_WII_SELF_RESTART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WII_SELF_RESTART_STACK_BYTES (32u * 1024u)
#define WII_SELF_RESTART_MIN_DOL_BYTES 256u
#define WII_SELF_RESTART_MAX_DOL_BYTES (16u * 1024u * 1024u)

struct wii_self_restart_layout {
	uintptr_t base;       /* 32-byte aligned start inside staging region */
	size_t ctx_size;      /* 32-byte aligned launch context size */
	size_t dol_size;      /* 32-byte aligned DOL image size */
	size_t stub_aligned;  /* 32-byte aligned loader stub size */
	size_t stack_size;    /* 32-byte aligned stub stack size */
	size_t total;         /* total staged bytes */
	uintptr_t dol_addr;   /* base + ctx_size */
	uintptr_t stub_addr;  /* dol_addr + dol_size */
	uintptr_t stack_top;  /* 16-byte aligned top of stack */
};

/* True on Wii builds (real Wii + Wii-profile frontend tests); false on PC. */
bool wii_self_restart_supported(void);

/* Build "<home_dir>/boot.dol" and "argv0=<home_dir>/boot.dol\n".
 * Rejects NULL/empty paths, non-SD/USB prefixes, path traversal (".."),
 * control chars, or paths exceeding the DOL argv0 limit (64 bytes). */
bool wii_self_restart_build_paths(const char* home_dir, char* dol_path_out,
								  size_t dol_path_cap, char* args_text_out,
								  size_t args_text_cap);

/* Compute a 32-byte-aligned [ctx][dol][stub][stack] staging layout inside
 * [region_base, region_base + region_size), placed at the top of the region
 * with full integer-overflow checks. */
bool wii_self_restart_compute_layout(uintptr_t region_base, size_t region_size,
									 size_t ctx_raw_size, size_t game_size,
									 size_t stub_size,
									 struct wii_self_restart_layout* out);

/* Reject any DOL header whose MEM2 sections or BSS extend at or above
 * `arena2_hi` (IOS/Starlet reserved memory at the top of MEM2). */
bool wii_self_restart_dol_mem2_safe(const uint8_t* header, size_t header_len,
									uintptr_t arena2_hi);

/* True iff the 3 big-endian 32-bit words at 0x80001800 contain an executable
 * branch instruction plus the Homebrew Channel "STUBHAXX" reload stub magic. */
bool wii_self_restart_hbc_stub_present(const uint32_t words[3]);

#if defined(CAVEWII_SELF_RESTART_TEST) || (defined(PLATFORM_WII) && defined(GEKKO))
struct cw_dol_launch_context;
/* Build an HBC-equivalent argv0-only launch context (`argc=1`, `<argv0>\0\0`)
 * via the hardware-proven cw_dol_prepare_launch_context API. */
bool wii_self_restart_prepare_context(const uint8_t* dol_image,
									  size_t game_size, const char* dol_path,
									  uint32_t dol_addr, uint32_t stack_top,
									  struct cw_dol_launch_context* ctx,
									  char* reason, size_t reason_size);
#endif

/* Wii-only point-of-no-return relaunch of "<home_dir>/boot.dol".
 * Never returns on success. Returns false (leaving clean HBC return) on any
 * validation/read/staging error or on non-Wii builds. */
bool wii_self_restart_exec(const char* home_dir);

#ifdef __cplusplus
}
#endif

#endif
