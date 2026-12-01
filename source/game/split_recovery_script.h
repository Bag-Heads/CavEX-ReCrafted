/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CaveWii_v2.
*/

/* split_recovery_6m -- the scripted split-screen recovery phase driver.
 *
 * CONTRACT: docs/split_recovery_profile.md. That file, not this header, is the
 * authority on the phases, the marker key names/types/order, the timeouts and
 * the failure diagnostics; tools/wii_telemetry_server.py is written against it.
 *
 * WHAT THIS IS. One profile (HW_RUN_PROFILE_SPLIT_RECOVERY_6M) drives, with no
 * human at the console, the three split-screen transitions docs/
 * local_splitscreen.md describes but that no unattended profile ever
 * exercised: a guest's controller LOSS and its neutral-gated recovery, a
 * guest's deliberate LEAVE and rejoin, and the host's SAVE AND QUIT -> title ->
 * in-process RELOAD with world and inventory state verified across the
 * teardown. Every assertion is made from OBSERVED production state; a marker
 * never says "the command was issued" (Astra ruling 2026-09-17 item 5).
 *
 * WHY IT IS A DRIVER AND NOT MAIN.C CODE. The transitions are driven through
 * the REAL production handlers -- local_menu_host_recovery_frame (which is
 * what calls controller_recovery_step/commit), local_pause_update/
 * local_pause_frame, client_session_request_local_leave -- by feeding those
 * handlers a synthetic owned input frame at main.c's existing call sites. This
 * file owns the frames, the phase machine, the baselines and the markers;
 * main.c keeps thin call sites that substitute the frame and apply the two
 * gates (auto-rejoin suppression, guest suspension).
 *
 * INERTNESS. Nothing here runs unless split_recovery_arm() was handed an ARMED
 * hw_run config whose profile is split_recovery_6m. Unarmed -- which is normal
 * play and every other profile -- split_recovery_frame() writes a zeroed
 * actions struct and returns, split_recovery_armed() is false, and
 * split_recovery_rig_create_allowed() refuses, so the world-deleting create
 * path in screen_select_world.c cannot be reached at all.
 *
 * TEARDOWN SURVIVAL. The run identity, the marker sequence, the clock and all
 * baselines live in this file's own file-static storage, which no world
 * teardown frees -- that is exactly what P4 needs (Astra ruling item 1).
 */

#ifndef GAME_SPLIT_RECOVERY_SCRIPT_H
#define GAME_SPLIT_RECOVERY_SCRIPT_H

#include <stdbool.h>
#include <stdint.h>

#include "../platform/input_owner.h" /* struct input_player_frame */

struct client_session;
struct split_layout;
struct server_rpc;
struct hw_run_config;

/* The ONE disposable world this profile may create, delete and reload. Defined
 * here and nowhere else: screen_select_world.c's harness create refuses every
 * other directory name, so no caller can ever point that delete somewhere the
 * player cares about. */
#define SPLIT_RECOVERY_RIG_WORLD "cw_recovery_rig"
#define SPLIT_RECOVERY_RIG_DISPLAY "Recovery Rig"
/* The rig world's fixed seed lives in hw_run_apply_profile (cfg->seed), not
 * here: --cw-seed must still be able to override it, and main.c hands
 * hw_run.seed_set/seed straight to the create. One source of truth. */

#define SPLIT_RECOVERY_BLOCKS 3
/* Digs per actor at P0: each actor digs its OWN column's three superflat
 * layers (the only deterministic pickup, see sr_guest_dig_cell). The guest then
 * places two blocks and the host one, so the guest keeps 1 and the host 2: both
 * baselines are NON-EMPTY (a populated round trip, not two empty inventories)
 * and DIFFERENT (an ownership swap shows in the hashes). */
#define SPLIT_RECOVERY_GUEST_DIGS 3
#define SPLIT_RECOVERY_HOST_DIGS 3
/* Chebyshev blocks the guest must put between itself and the host before
 * either digs. The pickup box is the body box expanded 1.0 in x/z
 * (entity_item.c), so anything past ~2 removes the race; 6 is generous and
 * still inside a few seconds of walking. */
#define SPLIT_RECOVERY_SEPARATION 6.0F
/* Per-phase and total bounds (docs/split_recovery_profile.md section 8). The
 * total is inside the profile's 360 s duration on purpose, so the driver's own
 * profile_done always precedes the harness window closing. */
/* P0 grew from 90 s to 120 s when it took on the two actors' dig+pickup
 * sequences (7 digs, each with its own bounded pickup wait, plus the
 * separation walk and the three placements). The per-phase budgets now sum to
 * 370 s against a 355 s total, so the TOTAL is the binding cap: a pathological
 * run reports "run:total timeout" rather than a phase timeout. Every run still
 * reports. */
#define SPLIT_RECOVERY_P0_MS 120000u
/* P1 is 40 s for every profile that arms this driver (split_portal_quit_4m
 * runs its P0..P2) EXCEPT split_recovery_6m, whose P1 is 60 s since it took
 * on the three SPLITMENU-HUD-2 frames (ROBOT-SPLITMENU, 2026-11-22): seven
 * new bounded waits -- inventory open 5 s, three frame writes 3 s each, host
 * Pause open 5 s and close 5 s, inventory close 5 s, 29 s worst case -- on
 * top of the ~10 s the loss and recovery already needed. For split_recovery_6m
 * the budgets now sum to 390 s against the same 355 s total, so the TOTAL is
 * still the binding cap and every run still reports. An honest run spends a
 * few frames per new step. split_portal_quit_4m keeps 40 s exactly (r2). */
#define SPLIT_RECOVERY_P1_MS 40000u
#define SPLIT_RECOVERY_P1_SPLITMENU_MS 60000u
/* The longest ONE on-demand frame write may take (ROBOT-SPLITMENU r2). main.c
 * times every write attempt and declares this much stall grace to the
 * watchdog around it; the driver refuses a frame whose write took longer --
 * written or not -- with "frame <name> write too slow <ms> ms". The write is
 * synchronous on the main thread, so no driver timeout can run WHILE it
 * blocks: past 3000 ms + this grace the watchdog's own HANG report is the
 * bound. Not yet measured on a console (the 1.2 MB banded dump). */
#define SPLIT_RECOVERY_SHOT_WRITE_MAX_MS 2000u
#define SPLIT_RECOVERY_P2_MS 60000u
#define SPLIT_RECOVERY_P3_MS 60000u
#define SPLIT_RECOVERY_P4_MS 90000u
#define SPLIT_RECOVERY_TOTAL_MS 355000u

/* The three on-demand frames of P1 (ROBOT-SPLITMENU): one per SPLITMENU-HUD-2
 * claim. The driver asks for a frame through split_recovery_actions.shot on
 * the frame AFTER it observed the claimed state and while it sends no input,
 * so the frame that is written is the state the marker names. main.c writes
 * it with the existing debug.auto_screenshot writer and reports it back in
 * split_recovery_ctx.shots_written; the marker goes out only then. */
enum split_recovery_shot {
	SPLIT_RECOVERY_SHOT_NONE = 0,
	SPLIT_RECOVERY_SHOT_INVENTORY, /* claim 1: split container, no hearts row */
	SPLIT_RECOVERY_SHOT_LOSTCARD,  /* claim 2: lost card over that container */
	SPLIT_RECOVERY_SHOT_SOLOPAUSE, /* claim 3: full-screen Pause, full pane */
	SPLIT_RECOVERY_SHOT_COUNT,
};
/* The file stem of a frame ("sr-c1-inv", "sr-c2-lostcard",
 * "sr-c3-solopause"), or NULL for NONE / out of range. main.c appends the
 * directory and the writer's own extension (.rgba on the Wii, .png on PC). */
const char* split_recovery_shot_name(unsigned shot);

enum split_recovery_phase {
	SPLIT_RECOVERY_IDLE = 0,
	SPLIT_RECOVERY_P0,
	SPLIT_RECOVERY_P1,
	SPLIT_RECOVERY_P2,
	SPLIT_RECOVERY_P3,
	SPLIT_RECOVERY_P4,
	SPLIT_RECOVERY_OK,
	SPLIT_RECOVERY_FAILED,
};

/* The four things the driver cannot do itself, supplied by main.c. Each one is
 * a seam a test replaces with a recorder, which is what makes the whole phase
 * machine drivable off-console. */
/* SR-KIT-PICKUP: an inventory summary, client view or server: used slots,
 * total item count, the FNV-1a slot hash the baselines use, and hotbar 0
 * (wire slot 36) as id << 8 | count (0 = empty). */
#define SPLIT_RECOVERY_INV_WORDS 4
/* host_server_inventory / split_recovery_inv_box_get results. BUSY: the
 * server thread held the snapshot lock at that instant (the main thread never
 * blocks on it); the row then says "server":"busy". */
enum split_recovery_inv_status {
	SPLIT_RECOVERY_INV_NONE = 0, /* nothing published yet */
	SPLIT_RECOVERY_INV_OK = 1,
	SPLIT_RECOVERY_INV_BUSY = 2,
};

struct split_recovery_hooks {
	/* svin_rpc_send_from({slot 1, guest generation}, call) -- the existing
	 * guest action mailbox, never a new transport. */
	bool (*rpc_guest)(void* user, struct server_rpc* call);
	/* svin_rpc_send_from({slot 0, generation 0}, call) -- the host owner
	 * source main.c already builds for player 0. The host needs it to dig its
	 * own baseline blocks; there is no give/creative shortcut. */
	bool (*rpc_host)(void* user, struct server_rpc* call);
	/* hw_telemetry_emit_observer(line). May refuse (ring full / quiesced);
	 * the driver then retries the SAME line with the SAME seq next frame. */
	bool (*emit)(void* user, const char* line);
	/* hw_telemetry_emit_profile_done(status). Called exactly once per run. */
	void (*profile_done)(void* user, const char* status);
	/* screen_sworld_create_exact(SPLIT_RECOVERY_RIG_DISPLAY, directory, ...) */
	bool (*create_world)(void* user, const char* directory);
	/* ephemeral config "autoload" = directory, then screen_set(select_world) */
	bool (*arm_autoload)(void* user, const char* directory);
	/* NULL when P4 will be able to arm the named-autoload hook, or the config
	 * value that already consumed it at boot. screen_select_world.c latches
	 * `autoload_done` for the process, so a card whose config carries an
	 * "autoload" key spends the latch before the driver ever runs -- P4 would
	 * then arm nothing and time out in silence. Checked at P0 BEFORE any world
	 * is deleted. */
	const char* (*autoload_conflict)(void* user);
	/* world_get_block on the CLIENT world -- the same client-visible state the
	 * renderer reads, never a server_local read from the main thread. Returns
	 * false when the cell is not resident yet (the caller waits). */
	bool (*block_at)(void* user, int x, int y, int z, uint32_t* id,
					 uint32_t* meta);
	/* ROBOT-R12KIT r2: server_local_sr_r12_kit_arm(on). The driver opens the
	 * server's kit window (true) only once the rig world IT created is
	 * loaded, and closes it (false) when the kit is seen, on every failure
	 * and on reset. Never called unless debug.sr_r12_kit=1 on an armed run.
	 * May be NULL. */
	void (*r12_kit_server)(void* user, bool on);
	/* SR-KIT-PICKUP (2026-11-24, diagnostic only): a SEPARATE observer line
	 * for the pickup diagnostic rows ("event":"sr_pickup_diag"), so the
	 * split_recovery marker stream -- its gapless seq, every graded row --
	 * stays byte-identical. NULL (every test that does not ask for them):
	 * no row is built at all. main.c: hw_telemetry_emit_observer. May refuse;
	 * the driver retries the same row on the next frame. */
	bool (*diag_emit)(void* user, const char* line);
	/* SR-KIT-PICKUP: the HOST's SERVER inventory, summarised by the server
	 * thread itself and copied into a mutex-guarded snapshot
	 * (split_recovery_inv_box_get) -- never an unsynchronised read of
	 * server_local from the main thread. Returns an enum
	 * split_recovery_inv_status; out is written only on OK. May be NULL. */
	int (*host_server_inventory)(void* user,
								 uint32_t out[SPLIT_RECOVERY_INV_WORDS]);
	void* user;
};

/* Everything the driver observes. All of it is client-visible state or an
 * existing safe snapshot -- never an unsynchronised read of server_local from
 * the main thread (Astra ruling item 5). */
struct split_recovery_ctx {
	struct client_session* host;  /* gstate.players[0] */
	struct client_session* guest; /* gstate.players[1] */
	const struct split_layout* layout;
	unsigned view_count;
	bool world_loaded;
	bool world_switch_pending;
	bool host_body;	 /* players[0].local_player != NULL */
	bool at_title;	 /* players[0].current_screen == &screen_title */
	/* The server's own simulation tick counter (g_srv_sim_ticks), read with an
	 * atomic relaxed load -- the same snapshot main.c already publishes as
	 * `server_time`. NOT gstate.world_time: that is a BASE stamp refreshed
	 * only when the server happens to send CRPC_TIME_SET (world load, sleep,
	 * the debug rigs), so it does not move during ordinary play and cannot
	 * witness that the world kept ticking. Measured 2026-09-17: P1 sat on it
	 * for its whole 40 s budget in the real PC app. */
	uint32_t sim_ticks;
	uint32_t epoch;	 /* clin_input_epoch() */
	/* gfx_height(): with `layout` it gives each owner's pane height, the same
	 * split_layout_rect main.c draws and hits with. */
	int screen_h;
	/* Bit k set = main.c's screenshot writer has WRITTEN frame k (enum
	 * split_recovery_shot): the file was written in full and closed without
	 * error. An observation, like everything else here. */
	uint32_t shots_written;
	/* The longest write ATTEMPT main.c has made for frame k, in ms, whether it
	 * succeeded or not (0 = none yet). Judged against
	 * SPLIT_RECOVERY_SHOT_WRITE_MAX_MS before shots_written is believed. */
	uint32_t shot_write_ms[SPLIT_RECOVERY_SHOT_COUNT];
	uint32_t now_ms; /* any monotonic ms source; the driver rebases it itself */
};

/* What main.c must apply this frame. Zeroed when the driver is unarmed, which
 * is what keeps every other profile and normal play byte-identical. */
struct split_recovery_actions {
	/* Do NOT let the existing `claimed |= world_ready` auto-join fire: the
	 * leave phase owns when the guest may come back (Astra ruling item 3). */
	bool suppress_autojoin;
	/* Substitute these for input_player_frame(0/1) at main.c's owner-menu
	 * call sites, and force the guest's menu/recovery call to run. */
	/* P0 only: the scripted guest has no controller, and main.c only marks a
	 * body "driven" (and so only keeps its capture_input, and so only runs its
	 * physics) while something is driving it. Without this the body could not
	 * FALL into the hole it just dug, so it stayed a block above its own drop
	 * -- outside the pickup box, which is the body box expanded 1.0 in x/z and
	 * ZERO in y -- and P0 failed "pickup never observed" with the block
	 * correctly removed. Measured in the real PC app, 2026-09-17: dig applied
	 * (cell 0,3,7 grass -> air), guest y stuck at 5.62, count 0.
	 * Cleared from P1 on, where the driver needs main.c recovery consumer to
	 * see the guest frame instead. */
	bool drive_guest_body;
	/* P0 separation step only: ALSO hold FORWARD/JUMP, so the guest walks out
	 * of the host pickup box before either of them digs. Nothing walks once
	 * the baselines are taken. */
	bool drive_guest_walk;
	/* An unarmed driver must not release another profile's host walk. */
	bool host_walk_valid;
	bool drive_host_walk;
	bool guest_frame_valid;
	bool host_frame_valid;
	/* enum split_recovery_shot: write THIS frame (after its 2D pass) under
	 * split_recovery_shot_name(), once. 0 -- which is all an unarmed driver
	 * ever writes -- asks for nothing. */
	uint8_t shot;
	struct input_player_frame guest_frame;
	struct input_player_frame host_frame;
};

void split_recovery_arm(const struct hw_run_config* cfg,
						const struct split_recovery_hooks* hooks);
bool split_recovery_armed(void);

/* ROBOT-R12KIT (2026-11-22), items re-read for SPLITINV-MATCH (2026-11-23):
 * the approved r20 split-inventory picture's stacks
 * (tmp/jobs/ui-overhaul-1117/r20/fable/out/r20-fable-inventory-split.png,
 * player 2's pane; render_r20_fable.py craft_split `bag` + HOT), as
 * X(wire slot, id, count); durability 0 throughout. Main row 1 is slots
 * 9..13: log 3, planks 8, stick 16, coal 4, STONE 64 (the picture draws
 * terrain tile 1, smooth stone, not cobblestone). The hotbar is 36..42:
 * stone, planks 12, glass, torch, iron pickaxe (items tile 98), bucket,
 * bread; hotbar 7 and 8 (slots 43, 44) are EMPTY as in the picture.
 * The robot's dug dirt therefore lands in hotbar 7 (slot 43): a pickup
 * takes the first empty hotbar slot (inventory_crafting.c inv_on_collect,
 * hotbar before main; Beta InventoryPlayer.getFirstEmptyStack).
 * Test harness only: the server half hands these to the GUEST once, the
 * driver waits to see exactly these. Expand where blocks_data.h and
 * item_types.h are included. (The old r12 list had diamond ore for the
 * glass, no planks, hotbar 0 empty, one dirt in 43 and a fishing rod.) */
#define SPLIT_RECOVERY_R12_KIT(X) 	X(9, BLOCK_LOG, 3) 	X(10, BLOCK_PLANKS, 8) 	X(11, ITEM_STICK, 16) 	X(12, ITEM_COAL, 4) 	X(13, BLOCK_STONE, 64) 	X(36, BLOCK_STONE, 1) 	X(37, BLOCK_PLANKS, 12) 	X(38, BLOCK_GLASS, 1) 	X(39, BLOCK_TORCH, 1) 	X(40, ITEM_IRON_PICKAXE, 1) 	X(41, ITEM_BUCKET, 1) 	X(42, ITEM_BREAD, 1)
/* The hotbar index (and wire slot) the kitted guest's dug dirt lands in. */
#define SPLIT_RECOVERY_R12_KIT_DIRT_HOTBAR 7
#define SPLIT_RECOVERY_R12_KIT_DIRT_SLOT 43
/* debug.sr_r12_kit=1 on an armed run (main.c reads the setting and hands it
 * to split_recovery_r12_kit after split_recovery_arm; it never arms the
 * server half itself -- r2: the DRIVER does, through hooks.r12_kit_server,
 * and only while the rig world it created is loaded and the kit is not yet
 * seen; split_recovery_r12_kit_on() is true only for an ARMED driver that was
 * told 1). Default off: nothing below runs and every
 * step, frame and telemetry row is what it was.
 *  - driver half: P0 waits (5 s, "r12 kit never observed") for the kit in the
 *    guest's client inventory before anything is counted or snapshotted; the
 *    guest holds the hotbar slot its dirt is in (the pickup takes the first
 *    empty hotbar slot, 7; hotbar 0 holds the kit's stone); and the c1 frame waits for the recipe
 *    list's first cold sweep, at most 3000 ms (p1.inventory_open then carries
 *    "sweep":"done"|"cap_3000ms" and "sweep_ms"). No effect unless armed.
 *  - server half (defined in source/network/server_local.c): one-shot. On
 *    the first stable update with an admitted guest it sets the kit through
 *    the ordinary guest inventory + owner-stamped slot echo, only if that
 *    inventory is completely empty (a rejoin or reload is never re-kitted)
 *    AND the loaded world's directory is SPLIT_RECOVERY_RIG_WORLD; an update
 *    that finds any other world loaded cancels the pending kit (r2). */
void split_recovery_r12_kit(bool on);
bool split_recovery_r12_kit_on(void);
void server_local_sr_r12_kit_arm(bool on);
/* SR-KIT-PICKUP (diagnostic only; defined in server_local.c): while armed,
 * the server thread summarises the HOST's inventory once per update and
 * publishes it with split_recovery_inv_box_publish; main.c arms it for an
 * armed split_recovery run only. Unarmed: one relaxed load per server
 * update, nothing else. */
void server_local_sr_host_inv_arm(bool on);
/* SR-KIT-PICKUP r2: the snapshot box both threads share, guarded by one
 * platform mutex (Astra r1: no hand-rolled seqlock). _init once on the main
 * thread before the server arm (idempotent; false if the mutex could not be
 * made, and then publish/get stay inert). _publish (server thread) locks and
 * copies all words in. _get (main) TRIES the lock and copies all words out
 * under it: OK, NONE before the first publish, BUSY while the writer holds
 * it -- the main thread never blocks here. */
bool split_recovery_inv_box_init(void);
void split_recovery_inv_box_publish(const uint32_t w[SPLIT_RECOVERY_INV_WORDS]);
int split_recovery_inv_box_get(uint32_t out[SPLIT_RECOVERY_INV_WORDS]);
void split_recovery_frame(const struct split_recovery_ctx* ctx,
						  struct split_recovery_actions* out);

/* The gate screen_sworld_create_exact() consults before it deletes anything:
 * true only while the driver is armed AND `directory` is the fixed rig world
 * above. No caller-chosen delete target, ever (lead ruling F1 #1). */
bool split_recovery_rig_create_allowed(const char* directory);

/* Observation for tests and for main.c's suspension gate. */
enum split_recovery_phase split_recovery_phase_now(void);
uint32_t split_recovery_seq_now(void);
unsigned split_recovery_step_now(void); /* the sub-step, for test diagnostics */
/* Full teardown of the file-static state. Production never calls this (a run
 * is one process); tests call it between cases. */
void split_recovery_reset(void);

#endif
