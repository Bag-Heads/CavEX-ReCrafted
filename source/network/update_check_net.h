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

/* Opt-in async HTTP update-check & signed HBC-safe .dol updater worker.
 *
 * Lives in CAVEX_MP_SOURCES (socket-bearing) so CAVEX_CLIENT_SOURCES
 * stays free of ws2_32 and socket symbols. Default OFF ("update.check": false):
 * zero threads, zero sockets, zero net_bringup_request() calls, zero stall. */

#ifndef UPDATE_CHECK_NET_H
#define UPDATE_CHECK_NET_H

#include "../game/test_profiles.h"
#include "../game/update_check.h"

#include <stdbool.h>
#include <stdint.h>

struct config;

/* Plain-HTTP signed-manifest endpoint placeholder (OSC is tabled; override
 * via config key "update.url" when hosting a GitHub Releases mirror/proxy). */
#define CW_UPDATE_DEFAULT_URL \
	"http://updates.cavex.invalid/cavex-recrafted/manifest.cwupd"

/* Compile-time monotonic release sequence and asset schema for anti-replay
 * and asset-compatibility gating. */
#ifndef CW_APP_RELEASE_SEQ
#define CW_APP_RELEASE_SEQ UINT64_C(1)
#endif
#ifndef CW_APP_ASSET_SCHEMA
#define CW_APP_ASSET_SCHEMA 1u
#endif

/* Boot-time cleanup: removes leftover boot.dol.tmp / boot.dol.bak.tmp /
 * meta.xml.tmp files from an interrupted download, and recovers boot.dol.prev
 * -> boot.dol if a power cut occurred inside the brief swap window. Safe to
 * call unconditionally at startup even when update.check is false. */
void update_cleanup_stale_temps(const char* home_dir);

/* Validate big-endian Wii/GameCube DOL binary header (256 bytes) against
 * expected file_size and Wii MEM1/MEM2 address ranges. */
bool update_dol_header_valid(const uint8_t hdr[256], uint32_t file_size);

/* True iff the compiled-in release Ed25519 pubkey is provisioned (non-zero
 * and not the publicly known zero-seed key). When false, "Update Now" stays
 * hidden and update_apply_start*() fails closed. */
bool update_apply_is_provisioned(void);

/* One-shot per launch (resettable via update_check_net_shutdown()).
 * When "update.check" is false/absent, returns immediately with zero network
 * or thread activity. */
void update_check_net_start(struct config* cfg, const char* current_version);

/* Non-blocking main-loop poll: advances Wii net_bringup wait, reaps finished
 * check/apply workers (reclaiming 64 KB MEM2 stacks on Wii), and publishes the
 * title notice + apply progress on the main thread. */
void update_check_net_poll(void);

/* Shutdown hook (call BEFORE net_bringup_shutdown()): marks in-flight workers
 * cancelled/abandoned, waits briefly to join cleanly without hanging shutdown,
 * and resets module + notice + apply state.
 * Returns true iff every worker exited cleanly and was joined (no live worker
 * abandoned). */
bool update_check_net_shutdown(void);

/* True when no bring-up wait or live/unreaped check worker is active. */
bool update_check_net_is_idle(void);

/* ---- Signed HBC-safe .dol self-updater ---------------------------------- */

/* Start async download + DOL header + SHA-256 verify + HBC-safe backup & swap
 * using the currently published verified signed manifest. Plain HTTP/1.0 only;
 * supports 250 ms cancel slices, 20 s stall timeout, 10 min total ceiling, and
 * optional signed meta.xml swap. */
bool update_apply_start(void);

/* Explicit-manifest overload for direct invocation and integration tests. */
bool update_apply_start_manifest(const struct update_manifest* manifest);

/* Request cancellation of an in-flight download/verify (wakes worker within
 * <= 250 ms; ignored once final boot.dol rename has begun). */
void update_apply_cancel(void);

/* Non-blocking main-thread poll for the apply worker (also called by
 * update_check_net_poll()). Reaps completed worker cleanly via thread_dispose. */
void update_apply_poll(void);

/* Snapshot current apply state and progress (optional `out`). */
enum update_apply_state update_apply_status(struct update_apply_progress* out);

/* Cancel/reap any active apply worker and reset apply state.
 * Returns true iff no live apply worker had to be abandoned. */
bool update_apply_shutdown(void);

/* True when no apply worker or bring-up wait is currently running. */
bool update_apply_is_idle(void);

#if CW_TEST_PROFILES
/* Committed B2 hardware-rig verifier key override (compiled OUT when
 * CW_TEST_PROFILES=0). Armed ONLY by main.c from CLI/cw_run_args.txt
 * --cw-ota-test-key so rig OTA runs use a separate non-release keypair.
 * Rejects NULL, all-zero, and the public zero-seed key; cleared on shutdown. */
bool update_check_net_set_rig_pubkey(const uint8_t pubkey[CW_ED25519_PUBKEY_SIZE]);
void update_check_net_clear_rig_pubkey(void);
#endif

#if defined(CAVEWII_TESTING)
/* Test-only seams — strictly stripped from production/shipping builds! */
enum update_apply_test_fault {
	UPDATE_FAULT_NONE = 0,
	UPDATE_FAULT_SWAP_RENAME = 1,              /* fail rename(boot.dol.tmp -> boot.dol) */
	UPDATE_FAULT_SWAP_AND_ROLLBACK_RENAME = 2, /* fail swap AND rollback rename */
};
void update_apply_set_pubkey_for_test(const uint8_t pubkey[32]);
void update_apply_set_home_dir_for_test(const char* dir);
void update_apply_set_release_seq_for_test(uint64_t seq);
void update_apply_set_asset_schema_for_test(uint32_t schema);
void update_apply_set_stall_timeout_for_test(uint32_t stall_ms);
void update_apply_set_fault_for_test(enum update_apply_test_fault fault);
void update_apply_set_finish_delay_ms_for_test(uint32_t delay_ms);
#endif

#endif
