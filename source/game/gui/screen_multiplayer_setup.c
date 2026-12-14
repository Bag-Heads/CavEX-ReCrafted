/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* NEW multiplayer setup screen (maintainer-requested, 2026-08-31), slices
 * v1 (name field + Quick Connect), v2 (saved server list: add/edit/
 * delete), and v3 (release-era GuiMultiplayer look: two-line rows,
 * per-row live ping/latency bars, Join/Direct Connect/Refresh) landed
 * together.
 *
 * CARVE-OUT #2 FRAMING (Wii-controller playability, CLAUDE.md's "Beta 1.7.3
 * parity vs. Wii-controller playability" section): Beta 1.7.3's own
 * GuiMultiplayer is just ONE address text field -- the username comes from
 * the launcher's session object, never typed in-game [740c583
 * GuiMultiplayer]. A Wii has no launcher and no keyboard, so neither half
 * of that contract can be reused verbatim: this screen adds an in-game name
 * field (OSK-driven, the same carve-out widget_osk.h already uses for
 * world create/rename) and a small saved-server list so a player never has
 * to re-type a whole "host:port" on a Wiimote. This is BUILT ON TOP of the
 * faithful baseline, per the "Beta 1.7.3 first, then build on top" rule:
 * the actual connect handshake this hands off to
 * (screen_multiplayer_connect.c's mpc_begin_connect) is completely
 * unchanged, still reads exactly mp.server + mp.username off
 * gstate.config_user, exactly like the interim PC-only path did before this
 * screen existed [screen_multiplayer_connect.c:143-199]. Net-new UI, no
 * Beta mechanic gets shortcut ahead of parity work by this landing.
 *
 * v3 STYLING REFERENCE (maintainer-requested 2026-08-31, GENERAL KNOWLEDGE
 * ONLY -- not a decompile citation): the two-line name/MOTD row, the
 * right-aligned "n/max" player count, and the 5-bar latency indicator all
 * mirror the LATER (release-era, post-Beta) Minecraft "GuiMultiplayer"
 * server list, from ordinary developer familiarity with that later UI --
 * this project's decompile pack is Beta 1.7.3-only and has no such screen
 * to cite [see CLAUDE.md's "Beta 1.7.3 FIRST" rule: this is an ADDITION on
 * top of the faithful base, gated behind carve-out #2 exactly like v1/v2
 * above, never a substitute for any 1.7.3 mechanic]. The wire-level ping
 * this reads (0xFE probe / 0xFF+string16 "MOTD\247online\247max" reply) is
 * the later "legacy server list ping" protocol, also general knowledge, not
 * decompiled -- see mps_ping_parse_response below. The bars are drawn as
 * flat colour quads (gfx_texture(false) + gutil_texquad_col), never sourced
 * from icons.png: Beta 1.7.3's own icons.png predates this indicator, and a
 * later game's icon asset would be shipping IP this project does not own.
 *
 * LAN discovery: evaluated and DEFERRED. Beta 1.7.3 has none (LAN discovery
 * is a much later MC feature), and an IOS UDP subnet broadcast/scan is
 * meaningfully more Wii network-stack risk than this slice's actual ask.
 * Quick Connect (servers[0], always the first list entry, kept as its own
 * button per the maintainer's explicit preference) covers the "get back
 * into the same server fast" need without it.
 *
 * SCREEN FLOW: screen_title's Multiplayer button now opens THIS screen
 * (screen_title.c title_activate); it is the only path in -- the old
 * direct screen_multiplayer_connect route is gone. Selecting a server here
 * (Quick Connect, a saved-list row's Join Server, Direct Connect's one-off
 * address, or the D-pad-direct Join on the selected row) writes
 * mp.server/mp.username into gstate.config_user and hands off to the
 * UNCHANGED screen_multiplayer_connect via the screen.h pointer -- see
 * mps_activate below.
 *
 * LIVE PING (v3): mps_ping_tick() runs a tiny per-frame state machine,
 * called unconditionally from screen_mps_update() every frame regardless of
 * which subview is showing, so a sweep keeps progressing while the player
 * is, say, editing a different row. Rows are probed SEQUENTIALLY, one
 * in-flight socket at a time (the Wii IOS socket-budget rule) via a
 * disposable background thread -- reusing thread.h's `thread_spawn_
 * disposable` + refcounted handoff pattern VERBATIM from
 * server_remote_transport.c's own `remote_connector_thread` /
 * `remote_connect_handoff` (the proven, already-hardware-certified answer
 * to "net_socket_connect can block unboundedly in DNS/TCP and must never
 * run on the render thread" -- re-deriving a second non-blocking connect
 * state machine from scratch when this codebase already has one built and
 * proven would be exactly the kind of shortcut CLAUDE.md's "do not take the
 * easy way out" rule warns against). The worker calls the EXISTING
 * net_socket_connect/_send/_receive primitives (source/platform/pc or wii/
 * net_socket.c) completely unmodified -- those are already the "nonblocking
 * connect, retry-to-EISCONN on Wii / nonblocking-connect+select on PC"
 * machinery the brief asks for, just wrapped as one blocking-shaped call;
 * running that wrapped call off the render thread is what makes it
 * non-blocking FROM the render thread's point of view, without touching
 * shared platform socket code the real (gameplay) MP connect path also
 * depends on.
 *
 * DEVIATION -- screen-side timeout is an ABANDON, not a hard cancel: this
 * project's net_socket.h has no mid-connect cancel primitive (by design --
 * see net_socket_connect's own doc comment), so a row that blows its
 * ~2s-connect / ~1.5s-reply budget is handled exactly like
 * remote_connect_handoff's own "abandoned" connector: the screen marks the
 * handoff abandoned (the worker's eventual write is dropped) and moves on
 * to the next row immediately, while the worker keeps running in the
 * background to its own natural bound and closes its own socket. This can
 * transiently leave more than one socket alive on Wii across an abandon
 * boundary; it is the SAME accepted, already-documented leak shape
 * thread.h's own `thread_dispose(t, false)` comment describes for the real
 * connector ("bounded by user connect attempts"), not a new risk class.
 *
 * DEVIATION -- the "red X-ish" unreachable bars state (spec item 2) is
 * drawn as five DIM RED bars, not a literal X glyph: gutil_util.h's flat-
 * quad primitive (gutil_texquad_col) is axis-aligned only, and the rotated
 * primitive that exists (gutil_texquad_rt_any) is texture-only, not a
 * flat-colour draw -- there is no rotated-flat-quad primitive to draw a
 * true diagonal X with. Paired with the red "Can't reach server" line 2
 * text, the state still reads unambiguously; a literal X icon is not
 * pursued here rather than adding a new rendering primitive for one label.
 *
 * DEVIATION from the literal v1/v2 design brief, still true in v3 and
 * documented per its own "note any place you deviated, with the reason"
 * instruction: the brief said "click a [saved-list] row = connect".
 * Implemented instead as click = SELECT, double-click (or the Join Server
 * button) = activate -- exactly screen_select_world.c's own established
 * world-row contract (slotlist_click_at's SLOT_LIST_CLICK_SELECT/_ACTIVATE,
 * screen_select_world.c:1015-1041). Reasons: (1) UI consistency with the
 * ONLY other saved-list screen in this codebase; (2) a single mis-click on
 * the Wii's IR pointer (the controller-playability rule's whole premise is
 * that pointer precision is not free) would otherwise silently dial an
 * unintended server. Quick Connect keeps the brief's "one click, no
 * confirmation" shape for the pinned/likely-intended target; the saved
 * list gets the safer, already-proven interaction instead. Also following
 * screen_select_world.c's own documented precedent (screen.h's comment
 * above screen_sworld_create_button_center): the bottom action strip is
 * POINTER-ONLY by design; a D-pad-only GUI_CLICK activates Join Server on
 * the D-pad-selected row directly, mirroring SWORLD_BUTTON_SELECT's own
 * D-pad-direct precedent exactly. */

#include "../../platform/input_glyph.h"
#include "screen.h"
/* Above the gate on purpose, same reason screen_multiplayer_connect.c
 * states: server_remote.h defines CAVEWII_MP_CLIENT. */
#include "../../network/server_remote.h"

#ifdef CAVEWII_MP_CLIENT

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../config.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../network/mp_codec.h"
#include "../../platform/audio.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/input_owner.h"
#include "../../platform/time.h"
#include "../game_state.h"
/* net_socket.h/thread.h ordered after game_state.h to match entity.h's own
 * convention of pulling <m-lib/m-dict.h> before ../platform/thread.h
 * [source/entity/entity.h:23,33]. */
#include "../../platform/net_socket.h"
#include "../../platform/thread.h"
#include "widget_osk.h"
#include "widget_slotlist.h"
#include "menu_header.h"
#include "r20_paint.h" /* call 5: Load's title strip */
#include "frontend_presentation.h"
#include "play_session.h"

#ifdef PLATFORM_WII
#include "../../platform/wii/net_bringup.h"
#endif

/* Beta login cap [740c583 Packet1Login.readPacketData], mirrored here so
 * the OSK field cannot even TYPE past it (mp_login_username_valid is still
 * called at save time -- belt-and-braces, same shape as every other
 * OSK-driven field in this codebase). */
#define MPS_USERNAME_MAX 16

#define MPS_FIELD_H 20

/* ---- MAIN view layout (logical units) ----------------------------------- */
#define MPS_TITLE_Y 8
#define MPS_NAME_LABEL_Y 20
#define MPS_NAME_ROW_Y 30
#define MPS_QUICK_ROW_Y 56
#define MPS_LIST_TOP 82
#define MPS_ROW_H 36 /* matches screen_select_world.c's world-row height */
#define MPS_ROW_CONTENT_W 216 /* widget_slotlist.c's own fixed row width
								* (list->width/2 - 108*s .. +108*s) */

/* ---- Edit-name subview layout (mirrors screen_rename_world.c) ---------- */
#define MPS_EN_TITLE_Y 8
#define MPS_EN_LABEL_Y 34
#define MPS_EN_FIELD_Y 44
#define MPS_EN_OSK_Y 84
#define MPS_EN_BTN_Y 190

/* ---- Add/Edit-server subview layout (mirrors screen_create_world.c) ---- */
#define MPS_ES_TITLE_Y 8
#define MPS_ES_NAME_LABEL_Y 24
#define MPS_ES_NAME_FIELD_Y 34
#define MPS_ES_ADDR_LABEL_Y 58
#define MPS_ES_ADDR_FIELD_Y 68
#define MPS_ES_OSK_Y 96
#define MPS_ES_BTN_Y 190

enum mps_view {
	MPS_VIEW_MAIN = 0,
	MPS_VIEW_EDIT_NAME,
	MPS_VIEW_EDIT_SERVER,
	MPS_VIEW_DIRECT_CONNECT,
};

/* Two-row classic layout: row 1 Join/Direct Connect/Add, row 2
 * Edit/Delete/Refresh/Back. Order matches the enum so mps_button_rect's
 * `button < 3` split lines up with the two physical rows. */
enum mps_button {
	MPS_BUTTON_JOIN = 0,
	MPS_BUTTON_DIRECT,
	MPS_BUTTON_ADD,
	MPS_BUTTON_EDIT,
	MPS_BUTTON_DELETE,
	MPS_BUTTON_REFRESH,
	MPS_BUTTON_BACK,
	MPS_BUTTON_COUNT,
};

static enum mps_view view;
/* UI card 05 r2: the remove-server confirmation answered Back -- reset()
 * reopens the Edit server form it was asked from (its drafts are kept). */
static bool mps_edit_return;
/* First list item the fixed three-row viewport shows (UI card 05). */
static size_t mps_scroll;
static void mps_remember_selection(void);
static void mps_return_focus(void);

/* Saved-server list state. */
static struct config_mp_server servers[CONFIG_MP_SERVER_LIST_MAX];
static size_t server_count;
static size_t gui_selection;
static struct slotlist server_slots;
static size_t delete_index;

/* Player name (the "active-target" mp.username -- see config.h). */
static char username_buf[MPS_USERNAME_MAX + 4];
static char username_edit_buf[MPS_USERNAME_MAX + 4];
static bool name_edit_latch;

/* Add/Edit-server subview scratch. */
static char edit_name_buf[CONFIG_MP_SERVER_NAME_CAP + 4];
static char edit_addr_buf[CONFIG_MP_SERVER_ADDRESS_CAP + 4];
static int edit_focus; /* 0 = name, 1 = address */
static bool edit_is_new;
static size_t edit_index;
static bool edit_latch;

/* Direct Connect subview scratch (one address field, no name -- uses the
 * already-saved username_buf, never persisted to servers[]/config.json). */
static char direct_addr_buf[CONFIG_MP_SERVER_ADDRESS_CAP + 4];
static bool direct_latch;

static struct osk_frontend osk;
static bool field_editor_open;
static char field_snapshot[CONFIG_MP_SERVER_ADDRESS_CAP + CONFIG_MP_SERVER_NAME_CAP + 8];
static unsigned sub_previous_down, sub_blocked;
static bool sub_seen, sub_connected;
static int sub_category;
static struct gutil_menu_focus sub_pointer;
/* The pointer rule memory of the forms (see the Join list). */
static struct osk_pointer_rest sub_rest;
static bool pointer_available;
static float pointer_x, pointer_y, pointer_angle;
static float tick_accum;
static int button_hover; /* -1 none; view-dependent index otherwise */
static bool quick_hover;

/* ---- Pure Beta-adjacent helpers (test targets) -------------------------- */

/* Trims both fields [740c583 String.trim, shared via screen_cworld_java_trim]
 * and validates the address with the SAME parser mpc_begin_connect uses
 * [740c583 GuiMultiplayer, mp_codec.h] -- so a saved entry can never fail to
 * parse later than it could have been caught here. `out` may be NULL for a
 * preview-only validity check (the Save button's enable rule). */
static bool mps_validate_entry(const char* name_in, const char* addr_in,
							   struct config_mp_server* out) {
	char trimmed_name[CONFIG_MP_SERVER_NAME_CAP];
	char trimmed_addr[CONFIG_MP_SERVER_ADDRESS_CAP];
	screen_cworld_java_trim(name_in, trimmed_name, sizeof(trimmed_name));
	screen_cworld_java_trim(addr_in, trimmed_addr, sizeof(trimmed_addr));
	if(!trimmed_name[0])
		return false;

	char host_scratch[MP_ADDRESS_HOST_CAPACITY];
	uint16_t port_scratch;
	if(!mp_address_parse(trimmed_addr, host_scratch, sizeof(host_scratch),
						 &port_scratch)
	   || host_scratch[0] == '\0')
		return false;

	if(out) {
		snprintf(out->name, sizeof(out->name), "%s", trimmed_name);
		snprintf(out->address, sizeof(out->address), "%s", trimmed_addr);
	}
	return true;
}

/* Pure array mutation on the file-scope `servers[]` -- gstate/disk-free, the
 * unit-test target (screen_mps_test_add_server et al.). Production callers
 * (mps_try_save_server/mps_delete_confirmed) follow up with
 * mps_persist_servers() to reach config.json; tests never do. */
static bool mps_array_add(const char* name_in, const char* addr_in) {
	if(server_count >= CONFIG_MP_SERVER_LIST_MAX)
		return false;
	struct config_mp_server entry;
	if(!mps_validate_entry(name_in, addr_in, &entry))
		return false;
	servers[server_count++] = entry;
	return true;
}

static bool mps_array_edit(size_t idx, const char* name_in,
						   const char* addr_in) {
	if(idx >= server_count)
		return false;
	struct config_mp_server entry;
	if(!mps_validate_entry(name_in, addr_in, &entry))
		return false;
	servers[idx] = entry;
	return true;
}

static bool mps_array_delete(size_t idx) {
	if(idx >= server_count)
		return false;
	for(size_t i = idx; i + 1 < server_count; i++)
		servers[i] = servers[i + 1];
	server_count--;
	return true;
}

/* A CHOSEN name (mp_codec.h mp_username_chosen): Packet1's 16-code-unit
 * login maximum [740c583 Packet1Login.readPacketData], the Beta account
 * alphabet, and never the project's own "CaveWii" -- the same rule
 * mpc_begin_connect and the autoconnect path apply, so Save here and the
 * join gate below can never disagree. */
static bool mps_username_valid(const char* text) {
	return mp_username_chosen(text);
}

/* Join gate (maintainer rule 2026-09-11, docs/mp_chat_auth_research_2026-09-11.md
 * "Player name"): no join without a chosen name. Every join path -- Join
 * Server, Quick Connect, Direct Connect -- commits through mps_activate, so
 * that one function holds the gate: the target is parked here, the name
 * editor opens, and a successful Save resumes exactly that join. Cancel
 * (mps_return_to_main) abandons it. */
static struct config_mp_server pending_join;
static bool join_pending;
static void mps_enter_edit_name(void);
/* Defined with the sub-editor activation rule below. */
static void mps_sub_focus_reset(void);
static void mps_settle_reset(void);

/* Direct Connect's own validity gate: address only, same parser as every
 * other address field in this screen, no name required (uses username_buf). */
static bool mps_direct_addr_valid(void) {
	char trimmed[CONFIG_MP_SERVER_ADDRESS_CAP];
	screen_cworld_java_trim(direct_addr_buf, trimmed, sizeof(trimmed));
	char host_scratch[MP_ADDRESS_HOST_CAPACITY];
	uint16_t port_scratch;
	return trimmed[0]
		&& mp_address_parse(trimmed, host_scratch, sizeof(host_scratch),
							&port_scratch)
		&& host_scratch[0];
}

/* ---- Ping wire parsing + latency->bars mapping (pure, test targets) ----- */

/* MP_TEXT_CAPACITY + 1: large enough to hold the full decoded display
 * string (mps_ping_parse_response already bounds units < MP_TEXT_CAPACITY)
 * with room for the NUL, so the copy into motd[] can never truncate -- the
 * row draw itself only shows the leading ~27 columns regardless. */
#define MPS_PING_MOTD_CAP (MP_TEXT_CAPACITY + 1)

struct mps_ping_status {
	char motd[MPS_PING_MOTD_CAP];
	int32_t online; /* -1 = unknown/unparsed */
	int32_t max;	/* -1 = unknown/unparsed */
};

/* Overflow-safe non-negative decimal parse; anything non-numeric (including
 * empty) reports -1 (unknown) rather than garbage, and any value that would
 * overflow int32_t clamps to INT32_MAX instead of wrapping -- the "huge
 * values" hostile case. */
static int32_t mps_parse_ping_count(const char* s) {
	if(!s || !*s)
		return -1;
	int64_t v = 0;
	for(const char* p = s; *p; p++) {
		if(*p < '0' || *p > '9')
			return -1;
		v = v * 10 + (*p - '0');
		if(v > INT32_MAX)
			return INT32_MAX;
	}
	return (int32_t)v;
}

/* Parses a legacy server-list "ping" reply: Beta's own Packet255 Disconnect
 * shape (0xFF + string16) [740c583 Packet255KickDisconnect], repurposed by
 * later servers as an out-of-band status reply to a bare 0xFE probe byte --
 * GENERAL KNOWLEDGE (this file's header comment), not a b1.7.3 decompile
 * citation. Payload is "MOTD\247online\247max" (\247 = U+00A7, Beta's own
 * section-sign separator/colour-code byte, transcoded via the SAME single-
 * byte display charset gutil_text already renders
 * [mp_utf16_to_display, mp_codec.h]). `data`/`len` is whatever ONE recv()
 * call returned -- no re-framing/buffering across calls, matching the
 * "servers that say nothing within budget are bars-only" contract this
 * function's only caller (mps_ping_worker) implements.
 *
 * Returns false only when the frame is structurally unsafe to read
 * (wrong lead byte, a negative/oversized string16 length, or fewer bytes
 * present than the length promises -- the hostile/truncated cases). A
 * well-formed string with fewer than two \247 separators still returns
 * true with the WHOLE string as motd and online/max left -1: a real
 * legacy (pre-ping) Beta kick reply is exactly that shape, and showing it
 * beats discarding it. Splitting only on the FIRST two separators (not a
 * smarter delimiter-aware scan) deliberately mirrors that later client's
 * own historical shape: a MOTD containing a colour code mis-splits there
 * too. */
static bool mps_ping_parse_response(const uint8_t* data, size_t len,
									struct mps_ping_status* out) {
	if(!data || !out || len < 3 || data[0] != MP_PACKET_DISCONNECT)
		return false;

	int16_t raw_units
		= (int16_t)(((uint16_t)data[1] << 8) | (uint16_t)data[2]);
	if(raw_units < 0)
		return false; /* hostile negative length */
	size_t units = (size_t)raw_units;
	if(units >= MP_TEXT_CAPACITY)
		return false; /* would not fit mp_utf16's fixed buffer */
	if(len < 3 + units * 2)
		return false; /* truncated: fewer bytes than the length promises */

	struct mp_utf16 text;
	text.length = units;
	for(size_t i = 0; i < units; i++)
		text.units[i] = ((uint16_t)data[3 + i * 2] << 8)
			| (uint16_t)data[3 + i * 2 + 1];

	char display[MP_TEXT_CAPACITY + 1];
	if(!mp_utf16_to_display(&text, display, sizeof(display)))
		return false; /* malformed surrogate -- fail closed, matching the
					   * codec's own convention elsewhere */

	memset(out, 0, sizeof(*out));
	out->online = -1;
	out->max = -1;

	size_t sep1 = SIZE_MAX, sep2 = SIZE_MAX;
	size_t dlen = strlen(display);
	/* Split on the LAST two section-sign markers (PARKING_LOT #95) so Beta
	 * MOTDs that carry 0xA7 colour codes are preserved intact instead of
	 * truncating at the first colour escape. */
	for(size_t i = dlen; i > 0; i--) {
		if((unsigned char)display[i - 1] != 0xA7)
			continue;
		if(sep2 == SIZE_MAX)
			sep2 = i - 1;
		else {
			sep1 = i - 1;
			break;
		}
	}

	if(sep1 != SIZE_MAX && sep2 != SIZE_MAX) {
		display[sep1] = '\0';
		display[sep2] = '\0';
		snprintf(out->motd, sizeof(out->motd), "%s", display);
		out->online = mps_parse_ping_count(display + sep1 + 1);
		out->max = mps_parse_ping_count(display + sep2 + 1);
	} else {
		snprintf(out->motd, sizeof(out->motd), "%s", display);
	}
	return true;
}

/* Latency -> signal-bar count. These ms cuts are this screen's OWN choice
 * (general knowledge: release-era GuiMultiplayer buckets ping into 5 bars;
 * Beta 1.7.3 has no such UI to decompile a threshold from -- see header
 * comment). Spec: 5 bars <150ms, 4 <300, 3 <600, 2 <1000, 1 otherwise;
 * negative (not-yet-known) latency reports 0 (empty/gray, drawn separately
 * from the "reachable" state by the caller). */
static int mps_ping_bars_for_latency(int32_t latency_ms) {
	if(latency_ms < 0)
		return 0;
	if(latency_ms < 150)
		return 5;
	if(latency_ms < 300)
		return 4;
	if(latency_ms < 600)
		return 3;
	if(latency_ms < 1000)
		return 2;
	return 1;
}

/* ---- TOCTOU-safe ping-timeout revalidation (pure, test target) ---------
 * (audit finding 2, 2026-08-31.) mps_ping_tick's timeout branch snapshots
 * done/phase/phase_start under the lock, releases it, then decides "did the
 * deadline pass" -- but the worker can finish (or advance phase A -> B,
 * which grants its own fresh budget) in the gap before the lock is
 * reacquired. Blindly abandoning at that point discards a probe that may
 * have just SUCCEEDED and leaks a worker that has ALREADY finished (the
 * same needless-leak shape finding 1 fixes in mps_ping_reset_sweep).
 * mps_ping_tick reacquires the lock, re-reads done (and, if still false,
 * recomputes the deadline from the re-read phase/phase_start -- harmless
 * even when the phase did not change, and exactly what gives an advanced
 * phase its own fresh budget instead of phase A's already-expired one),
 * then asks this pure function what to do. Kept clock/lock-free so it is
 * headless-testable (screen_mps_test_ping_toctou_decide). */
enum mps_ping_toctou_action {
	MPS_PING_TOCTOU_WAIT = 0,
	MPS_PING_TOCTOU_CONSUME_DONE,
	MPS_PING_TOCTOU_ABANDON,
};

static enum mps_ping_toctou_action
mps_ping_toctou_decide(bool done_now, bool deadline_now_reached) {
	if(done_now)
		return MPS_PING_TOCTOU_CONSUME_DONE;
	return deadline_now_reached ? MPS_PING_TOCTOU_ABANDON
								: MPS_PING_TOCTOU_WAIT;
}

/* ---- Persistence glue (gstate/disk-touching; production only) ---------- */

/* Audit finding 3: sticky across mps_reset() ON PURPOSE (mps_reset() does
 * NOT clear it -- see that function's own comment) so a failed Join/Direct
 * Connect save is still visible after the round trip through
 * screen_multiplayer_connect and back ("shows the warning on return").
 * Cleared the moment any later save actually succeeds. */
static bool mps_save_failed;

static bool mps_persist_servers(void) {
	bool ok = config_write_server_list(&gstate.config_user, servers,
									   server_count)
		&& config_save(&gstate.config_user, "config.json");
	mps_save_failed = !ok;
	if(!ok)
		fprintf(stderr, "[mp-setup] failed to persist server list\n");
	return ok;
}

/* The scalar write-back (config.h's "active-target keys" contract): every
 * path that actually commits to connecting writes BOTH mp.server and
 * mp.username so mpc_begin_connect's unchanged read keeps working, then
 * hands off to the unchanged connect screen. */
static void mps_note_join_status(const struct config_mp_server* srv);
static void mps_ping_leave(void);
static void mps_activate(const struct config_mp_server* srv) {
	mps_remember_selection();
	mps_note_join_status(srv);
	if(!mp_username_chosen(username_buf)) {
		pending_join = *srv;
		join_pending = true;
		mps_enter_edit_name();
		return;
	}
	/* Finding 4: every activation leaves this screen for
	 * screen_multiplayer_connect, so text capture must be off first --
	 * covers Direct Connect (the only OSK subview that reaches mps_activate
	 * without already having called mps_return_to_main()'s
	 * input_text_enable(false)). A harmless no-op-safe call when called from
	 * MAIN (Join/Quick Connect), where text capture is already off. */
	input_text_enable(false);

	bool ok = config_set_string(&gstate.config_user, "mp.server", srv->address)
		&& config_set_string(&gstate.config_user, "mp.username", username_buf)
		&& config_save(&gstate.config_user, "config.json");
	mps_save_failed = !ok;
	if(!ok)
		fprintf(stderr, "[mp-setup] failed to save mp.server/mp.username\n");
	/* Finding 3: connecting matters more than persistence -- proceed to the
	 * connect screen regardless of `ok`. gstate.config_user's in-memory
	 * scalars are already correct even when the on-disk write failed, so
	 * mpc_begin_connect (unchanged) still connects with the right values;
	 * mps_save_failed being sticky is what surfaces the warning "on
	 * return" (see its own comment). */
	if(screen_multiplayer_connect) {
		mps_ping_leave();
		screen_set(screen_multiplayer_connect);
	} else
		fprintf(stderr,
				"[mp-setup] screen_multiplayer_connect not registered\n");
}

/* ---- Live ping subsystem (v3) -------------------------------------------- */

enum mps_ping_state {
	MPS_PING_IDLE = 0,	  /* not yet probed this screen visit */
	MPS_PING_PROBING,	  /* this row is the one currently in flight */
	MPS_PING_UNREACHABLE, /* connect failed, or the row's budget ran out */
	MPS_PING_REACHABLE,   /* connected; latency valid, status maybe unknown */
};

struct mps_row_ping {
	enum mps_ping_state state;
	int32_t latency_ms;
	bool has_status;
	struct mps_ping_status status;
};

static struct mps_row_ping row_ping[CONFIG_MP_SERVER_LIST_MAX];

/* The server's MOTD, the small grey line under its name in the Join row (r3,
 * maintainer 2026-11-20: back, as 0.1.1 showed it). The line is FITTED ONCE,
 * when the row's ping result is stored (mps_row_set_result), into this fixed
 * table -- the render only draws the cached string: no heap, no format and no
 * measuring per frame. row_motd_height is the gfx_height() the fit was made
 * for (0 = not fitted); the render refits a row only when that changes. */
#define MPS_MOTD_FIT_CAP (MPS_PING_MOTD_CAP + 3) /* the whole MOTD or its cut + "..." */
#define MPS_MOTD_SIZE 12
static char row_motd_fit[CONFIG_MP_SERVER_LIST_MAX][MPS_MOTD_FIT_CAP];
static int row_motd_height[CONFIG_MP_SERVER_LIST_MAX];
static unsigned mps_motd_fits; /* how many times a line was really fitted */
static void mps_motd_refit(size_t i);
/* The measured half of a row's right-hand status ("3 of 20 players", "45
 * ms"): formatted once, when the result is stored, never by the render. */
static char row_status_text[CONFIG_MP_SERVER_LIST_MAX][40];
static void mps_row_status_cache(size_t i) {
	if(i >= CONFIG_MP_SERVER_LIST_MAX)
		return;
	const struct mps_row_ping* p = &row_ping[i];
	row_status_text[i][0] = '\0';
	if(p->state != MPS_PING_REACHABLE)
		return;
	if(p->has_status && p->status.online >= 0 && p->status.max >= 0)
		snprintf(row_status_text[i], sizeof(row_status_text[i]),
				 "%d of %d players", (int)p->status.online, (int)p->status.max);
	else if(p->latency_ms >= 0)
		snprintf(row_status_text[i], sizeof(row_status_text[i]), "%d ms",
				 (int)p->latency_ms);
}
static void mps_motd_forget(size_t i) {
	if(i < CONFIG_MP_SERVER_LIST_MAX) {
		row_motd_fit[i][0] = '\0';
		row_motd_height[i] = 0;
	}
}

#define MPS_PING_CONNECT_BUDGET_MS 2000
#define MPS_PING_PHASE_B_BUDGET_MS 1500

/* Disposable-connector handoff, deliberately the SAME shape as
 * server_remote_transport.c's remote_connect_handoff -- see this file's
 * header comment for why that pattern is reused rather than reinvented. */
struct mps_ping_handoff {
	struct thread_mutex lock;
	int refs; /* 2: the worker + the screen */
	bool abandoned;
	bool done;
	char host[MP_ADDRESS_HOST_CAPACITY];
	uint16_t port;
	int phase;			  /* 0 = TCP connect (phase A), 1 = awaiting the
						   * 0xFE reply (phase B) */
	ptime_t phase_start;
	bool reachable;
	int32_t latency_ms;
	bool has_status;
	struct mps_ping_status status;
};

static size_t ping_cursor;	  /* next servers[] index to probe */
static bool ping_in_flight;
static size_t ping_row_index; /* which row `ping_handoff` belongs to */
static struct thread ping_thread;
static struct mps_ping_handoff* ping_handoff;
static bool ping_net_ready; /* PC: always true; Wii: gated on net_bringup */

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
static ptime_t s_test_ping_clock_base;
static int64_t (*s_test_ping_clock_fn)(void* user);
static void* s_test_ping_clock_user;
static struct screen_mps_test_socket_ops s_test_sock_ops;
static bool s_test_sock_ops_active;
#endif

static ptime_t mps_ping_now(void) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	if(s_test_ping_clock_fn) {
		int64_t ms = s_test_ping_clock_fn(s_test_ping_clock_user);
		if(ms < 0)
			ms = 0;
		return time_add_ms(s_test_ping_clock_base, (unsigned int)ms);
	}
#endif
	return time_get();
}

static bool mps_sock_init(char* err, size_t err_cap) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	if(s_test_sock_ops_active)
		return true;
#endif
	return net_socket_platform_init(err, err_cap);
}

static void mps_sock_cleanup(void) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	if(s_test_sock_ops_active)
		return;
#endif
	net_socket_platform_cleanup();
}

static net_socket_t mps_sock_connect(const char* host, uint16_t port, char* err,
									 size_t err_cap) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	if(s_test_sock_ops_active && s_test_sock_ops.connect)
		return (net_socket_t)s_test_sock_ops.connect(host, port, err, err_cap,
													 s_test_sock_ops.user);
#endif
	return net_socket_connect(host, port, err, err_cap);
}

static int mps_sock_send(net_socket_t sock, const void* data, size_t len) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	if(s_test_sock_ops_active && s_test_sock_ops.send)
		return s_test_sock_ops.send((intptr_t)sock, data, len,
									s_test_sock_ops.user);
#endif
	return net_socket_send(sock, data, len);
}

static int mps_sock_receive_timeout(net_socket_t sock, void* data, size_t len,
									unsigned timeout_ms) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	if(s_test_sock_ops_active && s_test_sock_ops.receive_timeout)
		return s_test_sock_ops.receive_timeout((intptr_t)sock, data, len,
											   timeout_ms,
											   s_test_sock_ops.user);
#endif
	return net_socket_receive_timeout(sock, data, len, timeout_ms);
}

static void mps_sock_close(net_socket_t sock) {
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
	if(s_test_sock_ops_active && s_test_sock_ops.close) {
		s_test_sock_ops.close((intptr_t)sock, s_test_sock_ops.user);
		return;
	}
#endif
	net_socket_close(sock);
}

/* What the list holds for the row being joined (a saved row is passed by its
 * own servers[] slot; Direct connect and the name gate's parked copy are
 * matched by address), else "not measured". Read by the connect card only. */
static struct mps_row_ping mps_join_ping;
static void mps_note_join_status(const struct config_mp_server* srv) {
	mps_join_ping = (struct mps_row_ping) {.state = MPS_PING_IDLE, .latency_ms = -1};
	for(size_t i = 0; i < server_count; i++)
		if(srv == &servers[i] || (!strcmp(srv->address, servers[i].address)
				&& !strcmp(srv->name, servers[i].name))) {
			mps_join_ping = row_ping[i];
			return;
		}
}

static void mps_ping_handoff_unref(struct mps_ping_handoff* h) {
	thread_mutex_lock(&h->lock);
	bool last = --h->refs == 0;
	thread_mutex_unlock(&h->lock);
	if(last) {
		thread_mutex_destroy(&h->lock);
		free(h);
	}
}

#define MPS_PING_FRAME_MAX (3u + (MP_TEXT_CAPACITY - 1u) * 2u)
#define MPS_PING_RECV_SLICE_MS 100u

/* Accumulate a complete 0xFF + string16 status reply across arbitrary TCP
 * segment boundaries under one shared deadline (MPS_PING_PHASE_B_BUDGET_MS),
 * exiting promptly if the UI abandons the row or the peer stays silent. */
static bool mps_ping_read_status_frame(net_socket_t sock,
									   struct mps_ping_handoff* h,
									   ptime_t phase_b_start,
									   struct mps_ping_status* out) {
	uint8_t buf[256];
	_Static_assert(sizeof(buf) >= MPS_PING_FRAME_MAX,
				   "ping status buffer must fit max MP_TEXT_CAPACITY frame");
	ptime_t deadline = time_add_ms(phase_b_start, MPS_PING_PHASE_B_BUDGET_MS);
	size_t got = 0;
	size_t want = 0;
	bool have_len = false;

	while(!have_len || got < want) {
		thread_mutex_lock(&h->lock);
		bool abandoned = h->abandoned;
		thread_mutex_unlock(&h->lock);
		if(abandoned)
			return false;

		ptime_t now = mps_ping_now();
		if(time_reached(now, deadline))
			return false;
		int32_t rem = time_diff_ms(now, deadline);
		unsigned slice = rem <= 0 ? 1u
			: (rem > (int32_t)MPS_PING_RECV_SLICE_MS ? MPS_PING_RECV_SLICE_MS
													 : (unsigned)rem);

		size_t req = have_len ? (want - got) : (sizeof(buf) - got);
		if(req == 0)
			return false;
		int r = mps_sock_receive_timeout(sock, buf + got, req, slice);
		if(r == NET_SOCKET_WOULDBLOCK)
			continue;
		if(r <= 0)
			return false;
		got += (size_t)r;

		if(got >= 1 && buf[0] != MP_PACKET_DISCONNECT)
			return false;
		if(!have_len && got >= 3) {
			int16_t raw_units
				= (int16_t)(((uint16_t)buf[1] << 8) | (uint16_t)buf[2]);
			if(raw_units < 0 || (size_t)raw_units >= MP_TEXT_CAPACITY)
				return false;
			want = 3u + (size_t)raw_units * 2u;
			have_len = true;
		}
	}
	return have_len && got >= want && mps_ping_parse_response(buf, want, out);
}

/* Runs entirely off the render thread. Connects via net_socket_connect(), then
 * reads the optional 0xFE/0xFF status reply via net_socket_receive_timeout()
 * bounded by the same MPS_PING_PHASE_B_BUDGET_MS deadline as the UI. */
static void* mps_ping_worker(void* user) {
	struct mps_ping_handoff* h = user;
	char host[MP_ADDRESS_HOST_CAPACITY];
	uint16_t port;
	thread_mutex_lock(&h->lock);
	snprintf(host, sizeof(host), "%s", h->host);
	port = h->port;
	thread_mutex_unlock(&h->lock);

	char err[64];
	bool session = mps_sock_init(err, sizeof(err));
	ptime_t connect_t0 = mps_ping_now();
	net_socket_t sock = session
		? mps_sock_connect(host, port, err, sizeof(err))
		: NET_SOCKET_INVALID;
	bool reachable = sock != NET_SOCKET_INVALID;
	int32_t latency = reachable ? time_diff_ms(connect_t0, mps_ping_now()) : -1;

	bool has_status = false;
	struct mps_ping_status status;
	memset(&status, 0, sizeof(status));

	if(reachable) {
		bool abandoned_now;
		ptime_t phase_b_start = mps_ping_now();
		thread_mutex_lock(&h->lock);
		abandoned_now = h->abandoned;
		if(!abandoned_now) {
			h->reachable = true;
			h->latency_ms = latency;
			h->phase = 1;
			h->phase_start = phase_b_start;
		}
		thread_mutex_unlock(&h->lock);

		if(!abandoned_now) {
			uint8_t probe = 0xFE;
			if(mps_sock_send(sock, &probe, 1) == 1)
				has_status = mps_ping_read_status_frame(sock, h, phase_b_start,
														&status);
		}
		mps_sock_close(sock);
	}
	if(session)
		mps_sock_cleanup();

	thread_mutex_lock(&h->lock);
	if(!h->abandoned) {
		h->reachable = reachable;
		h->latency_ms = latency;
		h->has_status = has_status;
		h->status = status;
	}
	/* Always signal completion so the deferred reaper can join & reclaim
	 * this worker's 64 KB MEM2 stack + LWP handle on Wii even after timeout. */
	h->done = true;
	thread_mutex_unlock(&h->lock);
	mps_ping_handoff_unref(h);
	return NULL;
}

/* Deferred reaper for timed-out/abandoned ping workers (eliminates the
 * 64 KB MEM2/LWP stack leak per dead server on Wii): parks the thread +
 * handoff until the worker exits its IOS socket call and sets h->done, then
 * joins and frees the stack on the main thread without ever blocking. */
#define MPS_PING_REAP_SLOTS 8
struct mps_ping_reap_slot {
	bool active;
	struct thread thread;
	struct mps_ping_handoff* handoff;
};
static struct mps_ping_reap_slot s_ping_reap[MPS_PING_REAP_SLOTS];
static uint32_t s_ping_reap_reclaimed;
static uint32_t s_ping_reap_overflow_leaked;

static size_t mps_ping_reap_active_count(void) {
	size_t n = 0;
	for(size_t i = 0; i < MPS_PING_REAP_SLOTS; i++)
		if(s_ping_reap[i].active)
			n++;
	return n;
}

static void mps_ping_reap_poll(void) {
	for(size_t i = 0; i < MPS_PING_REAP_SLOTS; i++) {
		if(!s_ping_reap[i].active)
			continue;
		bool done;
		thread_mutex_lock(&s_ping_reap[i].handoff->lock);
		done = s_ping_reap[i].handoff->done;
		thread_mutex_unlock(&s_ping_reap[i].handoff->lock);
		if(done) {
			thread_dispose(&s_ping_reap[i].thread, true);
			mps_ping_handoff_unref(s_ping_reap[i].handoff);
			s_ping_reap[i].handoff = NULL;
			s_ping_reap[i].active = false;
			s_ping_reap_reclaimed++;
		}
	}
}

static void mps_ping_park_for_reap(struct thread* t,
								   struct mps_ping_handoff* h) {
	mps_ping_reap_poll();
	for(size_t i = 0; i < MPS_PING_REAP_SLOTS; i++) {
		if(!s_ping_reap[i].active) {
			s_ping_reap[i].active = true;
			s_ping_reap[i].thread = *t;
			s_ping_reap[i].handoff = h;
			memset(t, 0, sizeof(*t));
			return;
		}
	}
	/* All 8 reaper slots simultaneously blocked in IOS: fall back to the
	 * bounded disposable abandon rather than ever blocking the UI thread. */
	thread_dispose(t, false);
	mps_ping_handoff_unref(h);
	s_ping_reap_overflow_leaked++;
}

/* Parks any active in-flight ping worker into the deferred reaper when leaving
 * the Multiplayer setup screen (Join, tab switch, Back, Delete confirm, or
 * process shutdown) so leaving the screen never strands an unjoined thread. */
static void mps_ping_leave(void) {
	mps_ping_reap_poll();
	if(ping_in_flight) {
		bool done;
		thread_mutex_lock(&ping_handoff->lock);
		done = ping_handoff->done;
		if(!done)
			ping_handoff->abandoned = true;
		thread_mutex_unlock(&ping_handoff->lock);
		if(done) {
			thread_dispose(&ping_thread, true);
			mps_ping_handoff_unref(ping_handoff);
		} else {
			mps_ping_park_for_reap(&ping_thread, ping_handoff);
		}
		ping_handoff = NULL;
		ping_in_flight = false;
	}
}

#define MPS_PING_SHUTDOWN_WAIT_MS 150u

bool screen_mps_ping_reap_poll(bool blocking_shutdown) {
	if(blocking_shutdown) {
		mps_ping_leave();
		ptime_t deadline = time_add_ms(time_get(), MPS_PING_SHUTDOWN_WAIT_MS);
		for(;;) {
			mps_ping_reap_poll();
			bool any_active = false;
			for(size_t i = 0; i < MPS_PING_REAP_SLOTS; i++) {
				if(s_ping_reap[i].active) {
					any_active = true;
					break;
				}
			}
			if(!any_active || time_reached(time_get(), deadline))
				break;
			thread_msleep(5);
		}
		for(size_t i = 0; i < MPS_PING_REAP_SLOTS; i++) {
			if(!s_ping_reap[i].active)
				continue;
			bool done;
			thread_mutex_lock(&s_ping_reap[i].handoff->lock);
			done = s_ping_reap[i].handoff->done;
			thread_mutex_unlock(&s_ping_reap[i].handoff->lock);
			/* Audit 2026-12-04 §1.1: never pass completed=true for a ping
			 * worker still stuck in IOS/DNS at shutdown (hangs LWP_JoinThread
			 * on Wii). Reclaim finished workers; honestly abandon stuck ones. */
			thread_dispose(&s_ping_reap[i].thread, done);
			mps_ping_handoff_unref(s_ping_reap[i].handoff);
			s_ping_reap[i].handoff = NULL;
			s_ping_reap[i].active = false;
			if(done)
				s_ping_reap_reclaimed++;
			else
				s_ping_reap_overflow_leaked++;
		}
		return s_ping_reap_overflow_leaked == 0;
	}
	mps_ping_reap_poll();
	return s_ping_reap_overflow_leaked == 0;
}

/* Abandons any in-flight probe and clears every row back to IDLE (gray,
 * "not yet pinged"). Called on screen entry, after a saved-list mutation,
 * and by the Refresh button. */
static void mps_ping_reset_sweep(void) {
	mps_ping_leave();
	for(size_t i = 0; i < CONFIG_MP_SERVER_LIST_MAX; i++) {
		row_ping[i].state = MPS_PING_IDLE;
		row_ping[i].latency_ms = -1;
		row_ping[i].has_status = false;
		mps_motd_forget(i);
	}
	ping_cursor = 0;
}

static void mps_ping_start_row(size_t idx) {
	char host[MP_ADDRESS_HOST_CAPACITY];
	uint16_t port;
	if(!mp_address_parse(servers[idx].address, host, sizeof(host), &port)
	   || host[0] == '\0') {
		row_ping[idx].state = MPS_PING_UNREACHABLE;
		ping_cursor++;
		return;
	}

	struct mps_ping_handoff* h = calloc(1, sizeof(*h));
	if(!h || !thread_mutex_init(&h->lock)) {
		free(h);
		row_ping[idx].state = MPS_PING_UNREACHABLE;
		ping_cursor++;
		return;
	}
	snprintf(h->host, sizeof(h->host), "%s", host);
	h->port = port;
	h->refs = 2;
	h->phase = 0;
	h->phase_start = mps_ping_now();

	/* Priority 32, same "mesher band" thread_spawn_disposable's other
	 * caller uses (server_remote_transport.c) -- background probe work
	 * never competes with render/server/mesher for the core. */
	if(!thread_spawn_disposable(&ping_thread, mps_ping_worker, h, 32)) {
		thread_mutex_destroy(&h->lock);
		free(h);
		row_ping[idx].state = MPS_PING_UNREACHABLE;
		ping_cursor++;
		return;
	}
	row_ping[idx].state = MPS_PING_PROBING;
	ping_handoff = h;
	ping_in_flight = true;
	ping_row_index = idx;
}

/* Shared tail of the "consume a finished handoff" path -- used both by the
 * ordinary done==true case below and by the TOCTOU-revalidated done case in
 * the timeout branch (finding 2). Joins (never abandons) because the worker
 * has already finished. */
/* Store one row's finished ping result (the ONE writer of a row's status),
 * and fit its MOTD line for the row there and then. */
static void mps_row_set_result(size_t idx, bool reachable, int32_t latency,
							   bool has_status,
							   const struct mps_ping_status* status) {
	if(idx >= server_count)
		return;
	row_ping[idx].state = reachable ? MPS_PING_REACHABLE : MPS_PING_UNREACHABLE;
	row_ping[idx].latency_ms = latency;
	row_ping[idx].has_status = has_status && status;
	if(has_status && status)
		row_ping[idx].status = *status;
	mps_row_status_cache(idx);
	mps_motd_refit(idx);
}
static void mps_ping_apply_done(bool reachable, int32_t latency,
								bool has_status,
								const struct mps_ping_status* status) {
	thread_dispose(&ping_thread, true);
	mps_ping_handoff_unref(ping_handoff);
	ping_handoff = NULL;
	ping_in_flight = false;
	mps_row_set_result(ping_row_index, reachable, latency, has_status, status);
	ping_cursor++;
}

/* Shared tail of the "abandon a still-live probe past its budget" path
 * (finding 2's revalidated timeout): parks the worker in s_ping_reap[] for
 * deferred non-blocking join/reclamation once the worker exits its bounded
 * receive or connect call. Caller must already hold+release the lock and have
 * set ping_handoff->abandoned = true before calling this. */
static void mps_ping_apply_abandon(bool reachable, int32_t latency) {
	mps_ping_park_for_reap(&ping_thread, ping_handoff);
	ping_handoff = NULL;
	ping_in_flight = false;
	if(ping_row_index < server_count) {
		/* Beta servers need not implement the later 0xFE status protocol.
		 * Its timeout cannot undo a completed TCP connection. */
		row_ping[ping_row_index].state = reachable ? MPS_PING_REACHABLE : MPS_PING_UNREACHABLE;
		row_ping[ping_row_index].latency_ms = reachable ? latency : -1;
		row_ping[ping_row_index].has_status = false;
		mps_row_status_cache(ping_row_index);
		mps_motd_forget(ping_row_index);
	}
	ping_cursor++;
}

/* The tiny per-frame state machine (brief item 4): call once per frame,
 * from every view, so a sweep keeps progressing no matter what subview the
 * player is looking at. */
static void mps_ping_tick(void) {
	mps_ping_reap_poll();
	if(ping_in_flight) {
		bool done, reachable = false, has_status = false;
		int32_t latency = -1;
		struct mps_ping_status status;
		int phase;
		ptime_t phase_start;
		memset(&status, 0, sizeof(status));

		thread_mutex_lock(&ping_handoff->lock);
		done = ping_handoff->done;
		phase = ping_handoff->phase;
		phase_start = ping_handoff->phase_start;
		if(done) {
			reachable = ping_handoff->reachable;
			latency = ping_handoff->latency_ms;
			has_status = ping_handoff->has_status;
			status = ping_handoff->status;
		}
		thread_mutex_unlock(&ping_handoff->lock);

		if(done) {
			mps_ping_apply_done(reachable, latency, has_status, &status);
			return;
		}

		unsigned budget_ms = phase == 0 ? MPS_PING_CONNECT_BUDGET_MS
										: MPS_PING_PHASE_B_BUDGET_MS;
		ptime_t deadline = time_add_ms(phase_start, budget_ms);
		if(time_reached(mps_ping_now(), deadline)) {
			/* Finding 2 (TOCTOU): re-lock and re-read before acting -- the
			 * worker may have finished, or advanced phase A -> B (its own
			 * fresh budget), in the gap between the snapshot above and this
			 * reacquire. */
			bool deadline_now_reached = false;
			thread_mutex_lock(&ping_handoff->lock);
			done = ping_handoff->done;
			if(done) {
				reachable = ping_handoff->reachable;
				latency = ping_handoff->latency_ms;
				has_status = ping_handoff->has_status;
				status = ping_handoff->status;
			} else {
				reachable = ping_handoff->reachable;
				latency = ping_handoff->latency_ms;
				phase = ping_handoff->phase;
				phase_start = ping_handoff->phase_start;
				budget_ms = phase == 0 ? MPS_PING_CONNECT_BUDGET_MS
										: MPS_PING_PHASE_B_BUDGET_MS;
				deadline = time_add_ms(phase_start, budget_ms);
				deadline_now_reached = time_reached(mps_ping_now(), deadline);
			}
			enum mps_ping_toctou_action action
				= mps_ping_toctou_decide(done, deadline_now_reached);
			if(action == MPS_PING_TOCTOU_ABANDON)
				ping_handoff->abandoned = true;
			thread_mutex_unlock(&ping_handoff->lock);

			if(action == MPS_PING_TOCTOU_CONSUME_DONE)
				mps_ping_apply_done(reachable, latency, has_status, &status);
			else if(action == MPS_PING_TOCTOU_ABANDON)
				mps_ping_apply_abandon(reachable, latency);
			/* MPS_PING_TOCTOU_WAIT: phase advanced and its recomputed
			 * deadline has not hit yet -- stay in flight, re-check next
			 * frame. */
		}
		return; /* one in-flight probe at a time */
	}

	if(!ping_net_ready || ping_cursor >= server_count)
		return;

	/* Reserve deferred-reap capacity before spawning a new probe so a 16-row
	 * sweep (or mid-sweep Refresh) can never exhaust s_ping_reap[] and lose a
	 * Wii stack/LWP join handle. Defers without blocking UI input. */
	if(mps_ping_reap_active_count() >= MPS_PING_REAP_SLOTS)
		return;

	mps_ping_start_row(ping_cursor);
}

#ifdef PLATFORM_WII
/* Same readiness gate screen_multiplayer_connect.c's MPC_BRINGUP state
 * uses (net_bringup_status/_request) -- the console may have no IP yet at
 * boot (~25s DHCP settle), and net_bringup_request is documented
 * idempotent, so calling it here alongside the connect screen's own call
 * is safe. A FAILED verdict just leaves every row at MPS_PING_IDLE
 * (gray/unknown) forever -- Join Server/Quick Connect/Direct Connect all
 * still work without a live ping; the real connect screen is what
 * surfaces an actual network error if the player tries to connect. */
static void mps_ping_poll_bringup(void) {
	if(ping_net_ready)
		return;
	enum net_bringup_state st = net_bringup_status(NULL, 0);
	if(st == NET_BRINGUP_READY)
		ping_net_ready = true;
	else if(st == NET_BRINGUP_NOT_STARTED)
		net_bringup_request();
}
#endif

/* ---- View transitions ---------------------------------------------------- */

static void mps_return_to_main(void) {
	input_text_enable(false);
	field_editor_open = false;
	join_pending = false; /* a cancelled name edit abandons the parked join */
	view = MPS_VIEW_MAIN;
	mps_return_focus();
}

static void mps_edit_server_focus(int field) {
	edit_focus = field;
	osk_frontend_bind(&osk, field ? edit_addr_buf : edit_name_buf,
		field ? sizeof(edit_addr_buf) : sizeof(edit_name_buf),
		field ? MP_ADDRESS_INPUT_MAX : CONFIG_MP_SERVER_NAME_CAP - 1);
	osk.address = field != 0;
}

static void mps_enter_edit_name(void) {
	input_text_enable(false);
	snprintf(username_edit_buf, sizeof(username_edit_buf), "%s",
			username_buf);
	osk_frontend_reset(&osk, username_edit_buf, sizeof(username_edit_buf),
		MPS_USERNAME_MAX, 0, false);
	name_edit_latch = false;
	tick_accum = 0.0f;
	button_hover = -1;
	mps_sub_focus_reset();
	view = MPS_VIEW_EDIT_NAME;
	/* bA-astra-join-name.png: the name screen IS the keyboard, and its commit
	 * key says what it does: "Save and join" when a join is parked behind the
	 * name (card 04's caller-provided word; reset() restored "Done"). */
	if(join_pending)
		osk_frontend_set_done_label(&osk, "Save and join");
	/* bA-astra-join-name.png: keys a player name cannot take are dark (the
	 * alphabet of mp_username_chosen: letters, digits, '_'). */
	{
		struct osk_key_mask name_keys = {{0}};
		osk_key_mask_allow_only(&name_keys,
			"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
		osk_frontend_set_key_mask(&osk, &name_keys);
	}
	field_editor_open = true;
	input_text_enable(true);
}

/* Parent actions and editable fields share one canonical target space.
 * SUB_TARGET_REMOVE exists only on the Edit server form (r2: "Remove server"
 * lives there, behind card 01's typed destructive confirmation). */
enum { SUB_TARGET_COMMIT=1, SUB_TARGET_CANCEL=2,
	SUB_TARGET_FIELD_A=3, SUB_TARGET_FIELD_B=4, SUB_TARGET_REMOVE=5,
	SUB_TARGET_LAST=SUB_TARGET_REMOVE };
/* A form opens on its first field: A types. Blank space does nothing under
 * the pointer rule, so the safe Back no longer has to be the opening focus. */
static int sub_focus=SUB_TARGET_FIELD_A;
static void mps_sub_focus_reset(void) {
	sub_focus=SUB_TARGET_FIELD_A;
	mps_settle_reset();
	sub_previous_down=sub_blocked=0;
	sub_seen=sub_connected=false;
	field_editor_open=false;
}

static void mps_enter_edit_server(bool is_new, size_t idx) {
	input_text_enable(false);
	edit_is_new = is_new;
	edit_index = idx;
	if(is_new) {
		edit_name_buf[0] = 0;
		edit_addr_buf[0] = 0;
	} else {
		snprintf(edit_name_buf, sizeof(edit_name_buf), "%s",
				servers[idx].name);
		snprintf(edit_addr_buf, sizeof(edit_addr_buf), "%s",
				servers[idx].address);
	}
	osk_frontend_reset(&osk, edit_name_buf, sizeof(edit_name_buf),
		CONFIG_MP_SERVER_NAME_CAP - 1, 0, false);
	mps_edit_server_focus(0);
	edit_latch = false;
	tick_accum = 0.0f;
	button_hover = -1;
	mps_sub_focus_reset();
	view = MPS_VIEW_EDIT_SERVER;
}

static void mps_enter_direct_connect(void) {
	input_text_enable(false);
	direct_addr_buf[0] = 0;
	osk_frontend_reset(&osk, direct_addr_buf, sizeof(direct_addr_buf),
		MP_ADDRESS_INPUT_MAX, 0, true);
	direct_latch = false;
	tick_accum = 0.0f;
	button_hover = -1;
	mps_sub_focus_reset();
	view = MPS_VIEW_DIRECT_CONNECT;
}

static void mps_try_save_name(void) {
	if(name_edit_latch || !mps_username_valid(username_edit_buf))
		return;
	name_edit_latch = true;
	snprintf(username_buf, sizeof(username_buf), "%s", username_edit_buf);
	/* screen_options.c's config_set_string + config_save pattern
	 * (screen_options.c:222-224). */
	bool ok = config_set_string(&gstate.config_user, "mp.username",
								username_buf)
		&& config_save(&gstate.config_user, "config.json");
	if(ok) {
		if(join_pending) {
			/* The join that opened this editor resumes with the new name. */
			struct config_mp_server target = pending_join;
			mps_return_to_main();
			mps_activate(&target);
			return;
		}
		mps_return_to_main();
	} else {
		fprintf(stderr, "[mp-setup] failed to save mp.username\n");
		name_edit_latch = false; /* stay, retryable */
	}
}

/* The "saved" state (DESIGN-LOCK Add a server, bAB2-astra-add-saved.png):
 * back on the Join list with the saved row focused and in view. */
static void mps_show_saved(size_t row) {
	gui_selection = row;
	mps_remember_selection();
	slotlist_set_count(&server_slots, server_count);
	slotlist_select(&server_slots, gui_selection, true);
	/* The list changed shape (a new row, or an existing row's address
	 * may have changed) -- restart the ping sweep rather than track
	 * per-row index validity through the mutation. */
	mps_ping_reset_sweep();
	mps_return_to_main();
}

static void mps_try_save_server(void) {
	if(edit_latch || !mps_validate_entry(edit_name_buf, edit_addr_buf, NULL))
		return;
	edit_latch = true;
	bool ok = edit_is_new ? mps_array_add(edit_name_buf, edit_addr_buf)
						  : mps_array_edit(edit_index, edit_name_buf,
										   edit_addr_buf);
	if(ok) {
		/* Return value deliberately unused here: mps_persist_servers()
		 * already updates the sticky mps_save_failed flag (audit finding
		 * 3), and the in-memory servers[] mutation above already succeeded
		 * either way, so this session's list stays correct even if the
		 * disk write failed -- the player just gets warned about it (see
		 * mps_render_main). */
		(void)mps_persist_servers();
		mps_show_saved(edit_is_new ? server_count - 1 : edit_index);
	} else {
		fprintf(stderr, "[mp-setup] failed to %s server entry\n",
				edit_is_new ? "add" : "edit");
		edit_latch = false; /* stay, retryable */
	}
}

/* Direct Connect never saves to servers[]/config.json (brief item 3) --
 * only the active-target mp.server/mp.username scalars mpc_begin_connect
 * reads are written, via the SAME mps_activate every other connect path
 * uses, just with a transient (non-array) entry backing it. */
static void mps_try_direct_connect(void) {
	if(direct_latch || !mps_direct_addr_valid())
		return;
	direct_latch = true;
	char trimmed[CONFIG_MP_SERVER_ADDRESS_CAP];
	screen_cworld_java_trim(direct_addr_buf, trimmed, sizeof(trimmed));
	struct config_mp_server transient;
	memset(&transient, 0, sizeof(transient));
	snprintf(transient.address, sizeof(transient.address), "%s", trimmed);
	mps_activate(&transient);
}

/* The confirm callback [screen_confirm.h contract, mirrors
 * screen_select_world.c:444-453's sworld_delete_confirmed]: re-entering this
 * screen re-reads the persisted list, so no manual slotlist/selection
 * fixup is needed here. */
static void mps_delete_confirmed(bool yes) {
	mps_edit_return = !yes;
	if(yes && delete_index < server_count) {
		mps_array_delete(delete_index);
		/* See mps_try_save_server's identical comment: mps_save_failed
		 * already tracks this. */
		(void)mps_persist_servers();
	}
	screen_set(&screen_multiplayer_setup_impl);
}

static void mps_delete_selected(void) {
	/* Reached only from the Edit server form (r2): the server that form is
	 * editing, which is the selected row. */
	if(view != MPS_VIEW_EDIT_SERVER || edit_is_new || edit_index >= server_count)
		return;
	gui_selection = edit_index;
	mps_remember_selection();
	delete_index = gui_selection;
	/* UI card 05: card 01's typed opener (bA-astra-confirm-delete.png). The
	 * subject is the raw saved name, never parsed back out of a sentence.
	 * YES removes the row and persists the list, so Back is the answer that
	 * changes nothing; the dialog is DESTRUCTIVE (it deletes a saved server),
	 * so with the pointer on screen "Remove server" fires only with the
	 * pointer resting on it and a fresh press. */
	screen_confirm_setup_subject(&(struct screen_confirm_spec) {
		.title = "Remove server?",
		.subject = servers[gui_selection].name,
		.consequence = "This only takes it off your list.",
		.yes_label = "Remove server",
		.no_label = "Back",
		.safe_answer = SCREEN_CONFIRM_ANSWER_NO,
		.cb = mps_delete_confirmed,
		.destructive = true,
	});
	mps_ping_leave();
	screen_set(&screen_confirm);
}

/* ---- UI card 05: the locked Join tab ------------------------------------
 * (r4-join-{wii,classic,gc}.png; DESIGN-LOCK "Join list": Round 4, the box
 * keeps its size and the list SCROLLS inside it.) Network, persistence and
 * keyboard transactions above stay authoritative; this layer owns only the
 * targets, their rectangles and the navigation between them.
 *
 * In 640x480 canvas pixels (height/480 scaled, centred):
 *   tabs Load / Create / Join   card 04's SHARED strip (screen.h
 *                               screen_play_tabs_layout / _draw: from 54,56,
 *                               34 high, 82 / 102 / 74 wide, gap 2) -- the
 *                               same rectangles as the Load and Create tabs
 *   card                        44,90   552x326 (fixed)
 *   title strip "Servers"       54,100  532x30 (Load's strip, call 5)
 *   Player name row             56,138  528x40
 *   list, THREE rows visible    56,186+48*k  528x42 (saved servers, then
 *                               "+ Add a server..." as the last list row)
 *   Direct connect / Edit server / Back   56|248|426, 364   184|170|158 x40
 *                               (each as wide as its label needs at 16 px)
 *   hint row                    card 01 locked row in the safe rectangle
 *
 * A on the highlighted server JOINS it (through mps_activate, so the name
 * gate still parks the join). -/+ only change the Load / Create / Join tab.
 * There is no Join button, no Previous / Next page and no page count: the
 * ids stay in the enums (the observer contract, screen.h) and have no
 * rectangle. "Edit server..." opens the Edit server form for the selected
 * server (r2, lead: no separate Server options card -- the lock shows none);
 * Remove server is a button of that form.
 *
 * REFRESH (r3, maintainer 2026-11-20: back, as in 0.1.1) is an action of the
 * HINT ROW, not a button of the card: "Refresh" on the gui_drop role (Remote
 * 2 / Classic Minus / GameCube Z), the lowest-priority hint, so Move and Back
 * stay reserved and the row never exceeds five. It restarts the ping sweep
 * without leaving the tab. By pad: that button. By pointer: the pointer
 * resting on the drawn "Refresh" cell and a fresh A (the pointer rule) -- the
 * ONE cell of the hint row the pointer acts on; it never takes the highlight.
 * As in 0.1.1 it is refused while a sweep is still running (each abandoned
 * probe would keep its worker and stack until its own time-out). The sweep
 * also restarts every time this tab opens and after every list change.
 *
 * Each server row shows the server's MOTD as a small grey line under its
 * name once the ping has it (r3, maintainer: back, as in 0.1.1); a row with
 * no MOTD keeps the locked single-line look.
 *
 * THE POINTER RULE (maintainer, cards 01-03): with the pointer on screen, A
 * acts only on the target the pointer has rested on for a full frame
 * (osk_pointer_rest_step, the same memory the keyboards use). The D-pad still
 * moves the highlight, but its target is never activated while the pointer is
 * on screen; blank space, the hint row and the frame the pointer is lost or
 * comes back do nothing. With the pointer off screen, D-pad + A. A pointer
 * press on a server row that is not the highlighted one only SELECTS it (the
 * list's standing click = select rule); the next fresh press joins. */
enum { MPS_FOCUS_NONE = -4, MPS_FOCUS_NAME = -3,
       MPS_FOCUS_QUICK = -2, MPS_FOCUS_LIST = -1 };
enum { MPS_TARGET_NAME = MPS_BUTTON_COUNT, MPS_TARGET_QUICK,
       MPS_TARGET_OPTIONS, MPS_TARGET_TAB_LOAD, MPS_TARGET_TAB_CREATE,
       MPS_TARGET_TAB_JOIN, MPS_TARGET_PREVIOUS, MPS_TARGET_NEXT,
       MPS_TARGET_ROW_BASE };
#define MPS_TARGET_ROW(i) (MPS_TARGET_ROW_BASE + (int)(i))
#define MPS_LIST_ROWS 3
#define MPS_LIST_Y 186
#define MPS_LIST_PITCH 48
#define MPS_STRIP_Y 366
/* Maintainer call 5 (2026-11-23, DESIGN-GAPS-2): the Join LIST's strip and
 * button row are Load's, so nothing moves when the tab changes -- the strip
 * 30 rows (was 28) with its title at (+10,+8), the three buttons at y 364
 * (was 366). Their widths stay as wide as their labels need (184 | 170 |
 * 158 across the same 528 px): "Direct connect..." does not fit Load's 170.
 * The Add / Edit / Direct forms (own pictures, own box) keep MPS_STRIP_Y. */
#define MPS_LIST_STRIP_Y 364
#define MPS_LIST_TITLE_H 30
static int mps_focus = MPS_TARGET_TAB_JOIN;
static struct gutil_menu_focus mps_pointer_focus;
static bool mps_pointer_owns;
/* The pointer rule's memory, and whether the last update carried a direction
 * edge (the observer never answers yes on such a frame). */
static struct osk_pointer_rest mps_rest;
static bool mps_last_nav;
static struct fep_rect mps_refresh_rect(void);

static void mps_remember_selection(void) {
 if(gui_selection < server_count)
  (void)play_session_remember_server(servers[gui_selection].name,
                                   servers[gui_selection].address, gui_selection);
}
/* Scroll the fixed three-row viewport so list item `item` is inside it. The
 * items are the saved servers followed by the Add row (index server_count). */
static void mps_reveal(size_t item) {
 size_t count = server_count + 1;
 size_t max = count > MPS_LIST_ROWS ? count - MPS_LIST_ROWS : 0;
 if(item < mps_scroll) mps_scroll = item;
 if(item >= mps_scroll + MPS_LIST_ROWS) mps_scroll = item + 1 - MPS_LIST_ROWS;
 if(mps_scroll > max) mps_scroll = max;
}
/* THE POINTER RULE across a transition (r2, Sol R-UI05a P2): every change of
 * page -- list <-> form <-> keyboard, and back from another screen -- forgets
 * where the pointer rested, on BOTH pages' memories. A control of the next
 * page that happens to sit under the pointer (the form's Back and the list's
 * Back overlap) needs its own full settled frame and a fresh A. */
static void mps_settle_reset(void) {
 mps_pointer_focus = (struct gutil_menu_focus){0};
 mps_rest = (struct osk_pointer_rest){0};
 sub_pointer = (struct gutil_menu_focus){0};
 sub_rest = (struct osk_pointer_rest){0};
 mps_last_nav = false;
}
static void mps_return_focus(void) {
 mps_focus = server_count ? MPS_FOCUS_LIST : MPS_BUTTON_ADD;
 mps_reveal(server_count ? gui_selection : 0);
 mps_settle_reset();
}
static bool mps_target_is_row(int target) {
 return target >= MPS_TARGET_ROW_BASE;
}
/* The row's saved address still parses: a hand-edited config.json can hold
 * one that does not, and such a row never starts a join. */
static bool mps_row_joinable(size_t i) {
 if(i >= server_count) return false;
 char host[MP_ADDRESS_HOST_CAPACITY]; uint16_t port;
 return mp_address_parse(servers[i].address, host, sizeof(host), &port)
        && host[0];
}
static bool mps_button_enabled(int button) {
 switch(button) {
 case MPS_BUTTON_DIRECT: case MPS_BUTTON_BACK: return true;
 case MPS_BUTTON_ADD: return server_count < CONFIG_MP_SERVER_LIST_MAX;
 /* The hint row's Refresh (r3). Refused while a sweep is running: audit
  * finding 1a, see mps_ping_reset_sweep. */
 case MPS_BUTTON_REFRESH: return server_count > 0 && ping_cursor >= server_count;
 default: return false; /* JOIN: A on the row joins; EDIT / DELETE: the form */
 }
}
/* Physical bounds are derived once for rendering and hit testing. */
static struct fep_rect mps_rect(int x,int y,int w,int h) {
 int height=gfx_height(), scale=height;
 return fep_rect((gfx_width()-640*scale/480)/2+x*scale/480,
                 y*scale/480,w*scale/480,h*scale/480);
}
static int mps_px(int n) { return n*gfx_height()/480; }
static struct gutil_button_bounds mps_bounds(struct fep_rect r) {
 return (struct gutil_button_bounds){r.x,r.y,r.w,r.h};
}
/* The Load / Create / Join strip is card 04's shared one (screen.h): the
 * Join tab draws and hit-tests the SAME rectangles as Load and Create. */
static void mps_tab_layout(struct menu_tab_strip* out) {
 screen_play_tabs_layout(gfx_width(),gfx_height(),PLAY_TAB_JOIN,out);
}
/* One list item (a saved server, or the Add row at index server_count): its
 * rectangle while it is inside the three-row viewport, else empty. */
static struct fep_rect mps_item_rect(size_t item) {
 if(item > server_count || item < mps_scroll || item >= mps_scroll + MPS_LIST_ROWS)
  return fep_rect(0,0,0,0);
 return mps_rect(56,MPS_LIST_Y+(int)(item-mps_scroll)*MPS_LIST_PITCH,528,42);
}
static struct fep_rect mps_target_rect(int target) {
 if(mps_target_is_row(target)) {
  size_t i=(size_t)(target-MPS_TARGET_ROW_BASE);
  if(i>=server_count) return fep_rect(0,0,0,0);
  return mps_item_rect(i);
 }
 if(target>=MPS_TARGET_TAB_LOAD && target<=MPS_TARGET_TAB_JOIN) {
  struct menu_tab_strip strip; mps_tab_layout(&strip);
  struct menu_rect r=strip.tabs[target-MPS_TARGET_TAB_LOAD];
  /* the drawn face: a closed word tab starts 8 rows lower (the kit) */
  struct gutil_button_bounds face=gutil_word_tab_face(
   (struct gutil_button_bounds){r.x,r.y,r.w,r.h},target==MPS_TARGET_TAB_JOIN);
  return fep_rect(face.x,face.y,face.width,face.height);
 }
 switch(target) {
 case MPS_TARGET_NAME: return mps_rect(56,138,528,40);
 case MPS_BUTTON_ADD: return mps_item_rect(server_count);
 case MPS_BUTTON_DIRECT: return mps_rect(56,MPS_LIST_STRIP_Y,184,40);
 case MPS_TARGET_OPTIONS: return mps_rect(248,MPS_LIST_STRIP_Y,170,40);
 case MPS_BUTTON_BACK: return mps_rect(426,MPS_LIST_STRIP_Y,158,40);
 case MPS_BUTTON_REFRESH: return mps_refresh_rect(); /* its hint cell, as drawn */
 default: return fep_rect(0,0,0,0);
 }
}
static bool mps_target_enabled(int target) {
 if(target==GUTIL_MENU_TARGET_NONE) return false;
 if(mps_target_is_row(target)) return (size_t)(target-MPS_TARGET_ROW_BASE)<server_count;
 switch(target) {
 case MPS_TARGET_NAME: case MPS_TARGET_TAB_LOAD: case MPS_TARGET_TAB_CREATE:
 case MPS_TARGET_TAB_JOIN: return true;
 case MPS_TARGET_OPTIONS: return gui_selection<server_count;
 case MPS_BUTTON_ADD: case MPS_BUTTON_DIRECT: case MPS_BUTTON_BACK:
 case MPS_BUTTON_REFRESH:
  return mps_button_enabled(target);
 default: return false; /* no Join button, pages, Quick Connect, Edit /
                         * Delete buttons: none has a rectangle */
 }
}
static int mps_focus_target(void) {
 if(mps_focus==MPS_FOCUS_LIST)
  return gui_selection<server_count?MPS_TARGET_ROW(gui_selection):GUTIL_MENU_TARGET_NONE;
 if(mps_focus==MPS_FOCUS_NAME) return MPS_TARGET_NAME;
 return mps_focus>=0?mps_focus:GUTIL_MENU_TARGET_NONE;
}
static void mps_focus_set_target(int target) {
 if(mps_target_is_row(target)) {
  gui_selection=(size_t)(target-MPS_TARGET_ROW_BASE); mps_focus=MPS_FOCUS_LIST;
  mps_reveal(gui_selection); slotlist_select(&server_slots,gui_selection,true);
  mps_remember_selection();
 } else {
  mps_focus=target;
  if(target==MPS_BUTTON_ADD) mps_reveal(server_count);
 }
}
static void mps_focus_revalidate(void) {
 if(!mps_target_enabled(mps_focus_target())) mps_focus=MPS_FOCUS_NONE;
}
static void mps_open_tab(enum play_tab tab) {
 mps_remember_selection();play_session_set_tab(tab);
 if(tab==PLAY_TAB_LOAD) { mps_ping_leave(); screen_set(&screen_select_world); }
 else if(tab==PLAY_TAB_CREATE) { mps_ping_leave(); screen_set(&screen_create_world); }
}
static void mps_activate_button(int button) {
 if(!mps_button_enabled(button)) return;
 audio_play_ui(SOUND_RANDOM_CLICK,1.0F,1.0F);
 mps_remember_selection();
 switch(button) {
 case MPS_BUTTON_DIRECT: mps_enter_direct_connect();break;
 case MPS_BUTTON_ADD: mps_enter_edit_server(true,0);break;
 case MPS_BUTTON_BACK: mps_ping_leave();screen_set(&screen_title);break;
 /* Ping every saved server again, here, without leaving the tab. */
 case MPS_BUTTON_REFRESH: mps_ping_reset_sweep();break;
 default:break;
 }
}
static void mps_activate_target(int target) {
 if(mps_target_is_row(target)) {
  /* A on the highlighted server joins it; the name gate is mps_activate's. */
  size_t i=(size_t)(target-MPS_TARGET_ROW_BASE);
  if(!mps_row_joinable(i)) return;
  mps_focus_set_target(target);
  audio_play_ui(SOUND_RANDOM_CLICK,1.0F,1.0F);
  mps_activate(&servers[i]);
  return;
 }
 if(target>=MPS_TARGET_TAB_LOAD && target<=MPS_TARGET_TAB_JOIN) {
  mps_open_tab((enum play_tab)(target-MPS_TARGET_TAB_LOAD));
  return;
 }
 switch(target) {
 case MPS_TARGET_NAME:mps_enter_edit_name();return;
 case MPS_TARGET_OPTIONS:
  /* "Edit server...": the Add / Edit form, prefilled with the selected
   * server (r2, lead; the lock shows no Server options card). */
  if(gui_selection>=server_count)return;
  audio_play_ui(SOUND_RANDOM_CLICK,1.0F,1.0F);
  mps_reveal(gui_selection);mps_remember_selection();
  mps_enter_edit_server(false,gui_selection);return;
 default:mps_activate_button(target);return;
 }
}
int screen_mps_focus_target(void) {
 int t=mps_focus_target();
 if(mps_target_is_row(t))return SCREEN_MPS_FOCUS_LIST;
 switch(t) {
 case MPS_TARGET_NAME:return SCREEN_MPS_FOCUS_NAME;
 case MPS_BUTTON_JOIN:return SCREEN_MPS_FOCUS_JOIN;
 case MPS_BUTTON_DIRECT:return SCREEN_MPS_FOCUS_DIRECT;
 case MPS_BUTTON_ADD:return SCREEN_MPS_FOCUS_ADD;
 case MPS_BUTTON_EDIT:return SCREEN_MPS_FOCUS_EDIT;
 case MPS_BUTTON_DELETE:return SCREEN_MPS_FOCUS_DELETE;
 case MPS_BUTTON_REFRESH:return SCREEN_MPS_FOCUS_REFRESH;
 case MPS_BUTTON_BACK:return SCREEN_MPS_FOCUS_BACK;
 case MPS_TARGET_OPTIONS:return SCREEN_MPS_FOCUS_OPTIONS;
 case MPS_TARGET_TAB_LOAD:return SCREEN_MPS_FOCUS_TAB_LOAD;
 case MPS_TARGET_TAB_CREATE:return SCREEN_MPS_FOCUS_TAB_CREATE;
 case MPS_TARGET_TAB_JOIN:return SCREEN_MPS_FOCUS_TAB_JOIN;
 case MPS_TARGET_PREVIOUS:return SCREEN_MPS_FOCUS_PREV;
 case MPS_TARGET_NEXT:return SCREEN_MPS_FOCUS_NEXT;
 default:return SCREEN_MPS_FOCUS_NONE;
 }
}
int screen_mps_server_count(void) { return (int)server_count; }
int screen_mps_view(void) {
 switch(view) {
 case MPS_VIEW_EDIT_NAME:return SCREEN_MPS_VIEW_NAME;
 case MPS_VIEW_EDIT_SERVER:return edit_is_new?SCREEN_MPS_VIEW_ADD:SCREEN_MPS_VIEW_EDIT;
 case MPS_VIEW_DIRECT_CONNECT:return SCREEN_MPS_VIEW_DIRECT;
 default:return SCREEN_MPS_VIEW_MAIN;
 }
}
static void mps_reset(struct screen* s, int width, int height) {
	(void)s;
	if(gstate.players[0].local_player)
		gstate.players[0].local_player->data.local_player.capture_input = false;
	input_pointer_enable(true);
	input_text_enable(false);

	server_count = 0;
	config_read_server_list(&gstate.config_user, servers,
							CONFIG_MP_SERVER_LIST_MAX, &server_count);

	/* No default name: an unset or legacy-default ("CaveWii") name loads as
	 * EMPTY so the field reads "not chosen" and the join gate opens the
	 * editor with a blank line, not a prefilled name the player must delete. */
	const char* cfg_user
		= config_read_string(&gstate.config_user, "mp.username", "");
	snprintf(username_buf, sizeof(username_buf), "%s",
			 mp_username_chosen(cfg_user) ? cfg_user : "");
	join_pending = false;

	view = MPS_VIEW_MAIN;
	pointer_available = false;
	button_hover = -1;
	quick_hover = false;
	bool edit_return = mps_edit_return;
	mps_edit_return = false;
	play_session_set_tab(PLAY_TAB_JOIN);
	mps_pointer_owns = false;
	name_edit_latch = false;
	edit_latch = false;
	direct_latch = false;
	tick_accum = 0.0f;

	gui_selection = 0;
	size_t remembered = play_session_server_index();
	const char* rn = play_session_server_name();
	const char* ra = play_session_server_address();
	if(remembered < server_count && !strcmp(servers[remembered].name, rn)
	   && !strcmp(servers[remembered].address, ra))
		gui_selection = remembered;
	else for(size_t i = 0; i < server_count; i++)
		if(!strcmp(servers[i].name, rn) && !strcmp(servers[i].address, ra)) {
			gui_selection = i; break;
		}
	/* Opens on the remembered server (r4-join-*.png: its row is the
	 * highlight, A joins), on Add when the list is empty. */
	mps_scroll = 0;
	mps_return_focus();
	/* mps_save_failed is DELIBERATELY NOT reset here (audit finding 3): a
	 * Join/Direct Connect that failed to persist hands off to
	 * screen_multiplayer_connect immediately, so the warning can only ever
	 * be SEEN once the player returns to this screen -- and every return
	 * path (Back from the connect screen, a failed connect routing back
	 * here, or simply re-entering from the title) runs this reset(). Left
	 * sticky, it survives that round trip; the next successful save (or a
	 * fresh mps_persist_servers()/mps_activate() failure) is what updates
	 * it next. */
	/* [740c583 GuiWorldSlot.GuiWorldSlot]-shaped viewport (row height 36),
	 * pushed down from screen_select_world.c's top=32 to MPS_LIST_TOP so the
	 * name field + Quick Connect row above it fit. */
	slotlist_reset(&server_slots, width, MPS_LIST_TOP * GFX_GUI_SCALE,
				  height - 64 * GFX_GUI_SCALE, MPS_ROW_H * GFX_GUI_SCALE,
				  server_count, gui_selection);

	/* Live ping: fresh sweep every time this screen is entered (brief item
	 * 4, "when the screen opens"). PC has no bring-up step (WSAStartup is
	 * instant); Wii gates behind the same net_bringup readiness the connect
	 * screen uses -- polled from mps_ping_poll_bringup() each frame. */
	mps_ping_reset_sweep();
#ifdef PLATFORM_WII
	ping_net_ready = false;
#else
	ping_net_ready = true;
#endif
	/* Back on the remove-server confirmation: the Edit server form it was
	 * asked from, with the drafts as they were and the highlight on Back (the
	 * answer that changes nothing). Nothing was removed, so the index holds. */
	if(edit_return && delete_index < server_count) {
		gui_selection = delete_index;
		mps_reveal(gui_selection);
		slotlist_select(&server_slots, gui_selection, true);
		edit_is_new = false;
		edit_index = delete_index;
		osk_frontend_reset(&osk, edit_name_buf, sizeof(edit_name_buf),
			CONFIG_MP_SERVER_NAME_CAP - 1, 0, false);
		mps_edit_server_focus(0);
		edit_latch = false;
		mps_sub_focus_reset();
		sub_focus = SUB_TARGET_CANCEL;
		view = MPS_VIEW_EDIT_SERVER;
	}
}


static int mps_pointer_target(void) {
 if(!pointer_available) return GUTIL_MENU_TARGET_NONE;
 for(int t=0;t<MPS_TARGET_ROW_BASE+(int)server_count;t++)
  {
   struct fep_rect tr=mps_target_rect(t);
   /* round 3: a tab is hit only on its painted pixels */
   bool is_tab=t>=MPS_TARGET_TAB_LOAD&&t<=MPS_TARGET_TAB_JOIN;
   if(is_tab?gutil_tab_face_hit((struct gutil_button_bounds){tr.x,tr.y,tr.w,tr.h},pointer_x,pointer_y)
    :fep_rect_hit(tr,pointer_x,pointer_y))return t;
  }
 return GUTIL_MENU_TARGET_NONE;
}
/* The bottom row, left to right. */
static const int mps_strip[]={MPS_BUTTON_DIRECT,MPS_TARGET_OPTIONS,MPS_BUTTON_BACK};
/* Reading order: tabs, Player name, the servers, Add, then the bottom row.
 * UP from the bottom row returns to the SELECTED server (so the row "Edit
 * server..." acts on is the one on screen); RIGHT from a list row drops to the
 * bottom row; LEFT from its first button steps back to the Add row. */
static void mps_navigate(bool up,bool down,bool left,bool right) {
 int t=mps_focus_target();
 bool add=mps_target_enabled(MPS_BUTTON_ADD);
 if(t>=MPS_TARGET_TAB_LOAD&&t<=MPS_TARGET_TAB_JOIN) {
  if(left||right)mps_focus=MPS_TARGET_TAB_LOAD+(t-MPS_TARGET_TAB_LOAD+(left?2:1))%3;
  else if(down)mps_focus=MPS_TARGET_NAME;
  return;
 }
 if(t==MPS_TARGET_NAME) {
  if(up)mps_focus=MPS_TARGET_TAB_JOIN;
  else if(down) {
   if(server_count)mps_focus_set_target(MPS_TARGET_ROW(0));
   else mps_focus_set_target(add?MPS_BUTTON_ADD:MPS_BUTTON_DIRECT);
  }
  return;
 }
 if(mps_target_is_row(t)) {
  if(up) {
   if(gui_selection)mps_focus_set_target(MPS_TARGET_ROW(gui_selection-1));
   else mps_focus=MPS_TARGET_NAME;
  } else if(down) {
   if(gui_selection+1<server_count)mps_focus_set_target(MPS_TARGET_ROW(gui_selection+1));
   else mps_focus_set_target(add?MPS_BUTTON_ADD:MPS_BUTTON_DIRECT);
  } else if(right)mps_focus=MPS_BUTTON_DIRECT;
  return;
 }
 if(t==MPS_BUTTON_ADD) {
  if(up) {
   if(server_count)mps_focus_set_target(MPS_TARGET_ROW(server_count-1));
   else mps_focus=MPS_TARGET_NAME;
  } else if(down||right)mps_focus=MPS_BUTTON_DIRECT;
  return;
 }
 /* The bottom row (or no focus at all). */
 if(up) {
  if(server_count)mps_focus_set_target(MPS_TARGET_ROW(gui_selection<server_count?gui_selection:0));
  else mps_focus_set_target(add?MPS_BUTTON_ADD:MPS_TARGET_NAME);
  return;
 }
 if(down)return;
 int at=-1;for(int i=0;i<3;i++)if(mps_strip[i]==t)at=i;
 if(left&&at==0&&add){mps_focus_set_target(MPS_BUTTON_ADD);return;}
 int dir=left?-1:1;
 for(int i=0;i<3;i++){at=(at+dir+3)%3;if(mps_target_enabled(mps_strip[at])){mps_focus=mps_strip[at];break;}}
}
/* THE POINTER RULE's decision, shared by the press and by the Join observer.
 * `rest` is osk_pointer_rest_step's answer for the frame. Returns the target
 * A acts on, or GUTIL_MENU_TARGET_NONE; *select_only is set when the press
 * only moves the selection onto a server row the pointer rests on. */
static int mps_ruled_target(int rest,int selected,bool* select_only) {
 *select_only=false;
 if(rest>=0) {
  if(!mps_target_enabled(rest))return GUTIL_MENU_TARGET_NONE;
  *select_only=mps_target_is_row(rest)&&rest!=selected;
  return rest;
 }
 if(rest==OSK_REST_DPAD&&mps_target_enabled(selected))return selected;
 return GUTIL_MENU_TARGET_NONE;
}
static void mps_update_main(struct screen* s,float dt) {
 (void)s; tick_accum+=dt;
 bool was_valid=pointer_available;
 pointer_available=input_pointer(&pointer_x,&pointer_y,&pointer_angle);
 /* The frame the pointer is lost carries no direction: the highlight cannot
  * be walked somewhere the returning pointer then seems to have chosen. */
 bool lost=was_valid&&!pointer_available;
 bool up=input_pressed(IB_GUI_UP),down=input_pressed(IB_GUI_DOWN);
 bool left=input_pressed(IB_GUI_LEFT),right=input_pressed(IB_GUI_RIGHT);
 bool nav=!lost&&(up||down||left||right);
 mps_last_nav=nav;
 mps_pointer_owns=gutil_menu_pointer_focus(&mps_pointer_focus,pointer_available,pointer_x,pointer_y,nav);
 mps_focus_revalidate();
 int hovered=mps_pointer_target();
 int rest=osk_pointer_rest_step(&mps_rest,pointer_available,hovered);
 /* THE POINTER RULE, case 4 (r3, Astra R-UI05b): the frame the pointer is
  * LOST ends the one highlight on Back -- the answer that joins nothing --
  * whatever else the frame carried. A server row left highlighted would be
  * joined by the next A with the Remote lowered, though the player never
  * chose it with the D-pad. The selected server is NOT forgotten
  * (gui_selection): UP from the bottom row returns to it, and only that
  * fresh direction (or a pointer settled on the row) makes A join again. */
 if(lost)mps_focus=MPS_BUTTON_BACK;
 /* A moving pointer takes the highlight onto a control. Never onto a server
  * row: a row is chosen by a press, so the pointer crossing the list on its
  * way to "Edit server..." cannot change which server that edits. Never onto
  * the hint row's Refresh either: it is not one of the card's controls. */
 if(mps_pointer_owns&&!mps_target_is_row(hovered)&&hovered!=MPS_BUTTON_REFRESH
    &&mps_target_enabled(hovered))
  mps_focus_set_target(hovered);
 if(nav)mps_navigate(up,down,left,right);
 if(input_pressed(IB_GUI_CLICK)) {
  bool select_only=false;
  int target=nav?GUTIL_MENU_TARGET_NONE
                :mps_ruled_target(rest,mps_focus_target(),&select_only);
  if(target!=GUTIL_MENU_TARGET_NONE) {
   if(select_only){mps_focus_set_target(target);audio_play_ui(SOUND_RANDOM_CLICK,1.0F,1.0F);}
   else{
    if(!mps_target_is_row(target)&&target!=MPS_BUTTON_REFRESH)mps_focus_set_target(target);
    mps_activate_target(target);
   }
  }
  return; /* the press is consumed whatever it did (R-C) */
 }
 /* -/+ (Classic / GameCube L/R) change the tab and nothing else. */
 bool previous=input_pressed(IB_GUI_PREVIOUS),next=input_pressed(IB_GUI_PAGE);
 if(previous!=next) {
  audio_play_ui(SOUND_RANDOM_CLICK,1.0F,1.0F);
  mps_open_tab((enum play_tab)menu_tab_step(PLAY_TAB_JOIN,3,previous,next));
  return;
 }
 if(input_pressed(IB_HOME)||input_pressed(IB_INVENTORY)){mps_activate_button(MPS_BUTTON_BACK);return;}
 /* Refresh by pad (the hint row's own button): after Back and the tab keys,
  * so a remap that puts it on one of those buttons never does two things. */
 if(input_pressed(IB_GUI_DROP))mps_activate_button(MPS_BUTTON_REFRESH);
}
/* "A press now starts the join of the selected server": what mp_play's rejoin
 * leg asks before it presses (main.c mpp_hook_menu_focus). True only on the
 * Join list with a chosen player name -- so the press cannot be parked behind
 * the name gate -- when the pointer rule would hand a fresh press to a
 * joinable server row: the highlighted row with the pointer off screen, or
 * the highlighted row the pointer rests on. mps_rest holds this frame's
 * pointer state, which is exactly what the next frame's press is judged on. */
bool screen_mps_focus_is_join(void) {
 if(gstate.players[0].current_screen!=&screen_multiplayer_setup_impl||view!=MPS_VIEW_MAIN)return false;
 if(input_held(IB_GUI_CLICK)&&!input_pressed(IB_GUI_CLICK))return false;
 if(!screen_multiplayer_connect||!mp_username_chosen(username_buf))return false;
 if(mps_last_nav)return false;
 bool select_only=false;
 int target=mps_ruled_target(mps_rest.valid?mps_rest.key:OSK_REST_DPAD,mps_focus_target(),&select_only);
 return mps_target_is_row(target)&&!select_only
  &&mps_row_joinable((size_t)(target-MPS_TARGET_ROW_BASE));
}
bool screen_load_focus_is_join(void) {
 return play_session_tab()==PLAY_TAB_JOIN&&screen_mps_focus_is_join();
}
/* Text fitted to `room` canvas pixels starting at x: align 0 left, 1 centred,
 * 2 right. ink 0 = Beta's idle button ink, 1 = hover yellow, 2 = disabled
 * grey, 3 = the dark card ink (no shadow), 4 = the orange "No answer",
 * 5 = white: a list row's own name while it is not selected (wave 2,
 * AUDIT-A front-end common 3: "row text that is not selected is drawn
 * greyer than the approved white"). */
#define MPS_INK_ROW 5
static int mps_label(int x,int y,int size,int room,const char* text,int align,int ink) {
 uint8_t rgb[6][3]={{0xE0,0xE0,0xE0},{0xFF,0xFF,0xA0},
  {0xA0,0xA0,0xA0},{53,53,53},{0xFF,0xAA,0x00},{0xFF,0xFF,0xFF}};
 /* the card ink follows the pack's box (53 on a Beta-coloured one) */
 gutil_card_ink(53,rgb[3]);
 char fit[256];fep_text_fit(fit,sizeof(fit),text,mps_px(size),mps_px(room));
 struct fep_rect at=mps_rect(x,y,room,0);int w=gutil_font_width(fit,mps_px(size));
 int px=align==1?at.x+(at.w-w)/2:align==2?at.x+at.w-w:at.x;
 gutil_text_rgb(px,at.y,fit,mps_px(size),ink!=3,rgb[ink][0],rgb[ink][1],rgb[ink][2]);
 return w;
}
/* ONE highlight: the pack's own Beta button row, blue with yellow ink when
 * focused (gutil_menu_row_draw's look at any width). */
static void mps_plate(struct fep_rect r,const char* label,bool enabled,bool focused) {
 if(!r.w)return;
 fep_widget(r,enabled&&focused);
 if(!enabled)fep_fill(r,0,0,0,110);
 if(!label)return;
 char fit[96];int size=mps_px(16);
 fep_text_fit(fit,sizeof(fit),label,size,r.w-mps_px(8));
 gutil_text_rgb(r.x+(r.w-gutil_font_width(fit,size))/2,r.y+(r.h-size)/2,fit,size,true,
               !enabled?0xA0:focused?0xFF:0xE0,!enabled?0xA0:focused?0xFF:0xE0,!enabled?0xA0:focused?0xA0:0xE0);
}
static void mps_draw_control(int target,const char* label,int focus) {
 mps_plate(mps_target_rect(target),label,mps_target_enabled(target),focus==target);
}
/* The card 01 locked hint row inside the safe rectangle (x32-607, y24-455):
 * Move (legend) / `act` on Select / Tab on -/+ when `tab` / `back`. Drawn
 * only; the pointer never acts on it. */
/* `refresh` (the Join list with a saved server) adds "Refresh" before Back at
 * the LOWEST priority: when the row is over the cap or too wide it is the
 * first hint dropped (the button still refreshes), Move (the reserved legend)
 * and Back (keep) never. *refresh_item is its item index, or -1. ONE layout
 * for the draw, the pointer's hit test and the test observer. */
static bool mps_hint_layout(const char* act,bool tab,bool refresh,const char* back,
                            struct gutil_hint_row* row,int* refresh_item) {
 struct input_player_frame prompts;input_prompt_frame(0,&prompts);
 bool one=prompts.glyphs[IB_GUI_UP]==prompts.glyphs[IB_GUI_DOWN]
  &&prompts.glyphs[IB_GUI_UP]==prompts.glyphs[IB_GUI_LEFT]
  &&prompts.glyphs[IB_GUI_UP]==prompts.glyphs[IB_GUI_RIGHT];
 struct gutil_hint_item items[5];int n=0;
 if(refresh_item)*refresh_item=-1;
 items[n++]=(struct gutil_hint_item){{IB_GUI_LEFT,IB_GUI_UP},one?1:2,"Move",0,false};
 items[n++]=(struct gutil_hint_item){{IB_GUI_CLICK},1,act,3,false};
 if(tab)items[n++]=(struct gutil_hint_item){{IB_GUI_PREVIOUS,IB_GUI_PAGE},2,"Tab",2,false};
 if(refresh) {
  if(refresh_item)*refresh_item=n;
  items[n++]=(struct gutil_hint_item){{IB_GUI_DROP},1,"Refresh",1,false};
 }
 items[n++]=(struct gutil_hint_item){{IB_INVENTORY},1,back,0,true};
 return gutil_hint_row_layout_locked(&prompts,mps_bounds(mps_rect(32,24,576,432)),false,
   GUTIL_HINT_ALIGN_CENTRE,items,n,1u<<0,row);
}
static void mps_hint_row(const char* act,bool tab,bool refresh,const char* back) {
 struct gutil_hint_row row;
 if(mps_hint_layout(act,tab,refresh,back,&row,NULL))gutil_hint_row_draw(&row);
}
/* The Join list's row: Move / Join (Select off a server) / Tab / Refresh /
 * Back. Refresh is advertised whenever there is a server to ping. */
static bool mps_main_hint_layout(struct gutil_hint_row* row,int* refresh_item) {
 return mps_hint_layout(mps_target_is_row(mps_focus_target())?"Join":"Select",true,
                        server_count>0,"Back",row,refresh_item);
}
/* Where "Refresh" is drawn in the hint row (glyph to label end): the pointer
 * hits exactly that. Empty when the row does not show it. */
static struct fep_rect mps_refresh_rect(void) {
 struct gutil_hint_row row;int item=-1;
 if(view!=MPS_VIEW_MAIN||!mps_main_hint_layout(&row,&item)||item<0)return fep_rect(0,0,0,0);
 for(int k=0;k<row.count;k++)
  if(row.cells[k].item==item)
   return fep_rect(row.cells[k].rect.x,row.cells[k].rect.y,
                   row.cells[k].rect.width,row.cells[k].rect.height);
 return fep_rect(0,0,0,0);
}
static void mps_draw_pointer(void) {
 if(!pointer_available)return;
 gfx_bind_texture(&texture_pointer);
 gutil_texquad_rt_any(pointer_x,pointer_y,glm_rad(pointer_angle),0,0,256,256,48,48);
}
/* Original pixel shapes; measured latency, unknown and failure are distinct.
 * The renderer does not turn a missing legacy status response into a success. */
static int mps_ping_frame(const struct mps_row_ping* p,float t) {
 if(p->state==MPS_PING_UNREACHABLE)return 1;
 if(p->state==MPS_PING_PROBING)return 7+(int)(t/0.4f)%2;
 if(p->state==MPS_PING_REACHABLE&&p->latency_ms>=0)
  return mps_ping_bars_for_latency(p->latency_ms)+1;
 return 0;
}
/* One 16-px frame of the reception sheet at 32x32, its colours multiplied by
 * `tint` / 255. False when the pack has no sheet (the caller draws shapes). */
static bool mps_ping_sheet_frame(int x,int y,int frame,uint8_t tint) {
 const struct tex_gfx* tex=&texture_menu_reception;
 if(!(tex->data&&tex->width>=144&&tex->height>=16))return false;
 struct fep_rect r=mps_rect(x,y,32,32);
 float u0=(float)(frame*16)/(float)tex->width;
 float u1=(float)(frame*16+16)/(float)tex->width;
 float v1=16.0F/(float)tex->height;
 gfx_bind_texture((struct tex_gfx*)tex);
 gfx_draw_quads_flt(4,
  (float[]){r.x,r.y,-2,r.x+r.w,r.y,-2,r.x+r.w,r.y+r.h,-2,r.x,r.y+r.h,-2},
  (uint8_t[]){tint,tint,tint,255,tint,tint,tint,255,tint,tint,tint,255,tint,tint,tint,255},
  (float[]){u0,0,u1,0,u1,v1,u0,v1});
 return true;
}
static void mps_draw_ping_at(int x,int y,const struct mps_row_ping* p,float t) {
 int frame=mps_ping_frame(p,t);
 /* The approved sheet has nine 16px frames. UVs are normalized because
  * gutil_texquad's fixed 1/256 coordinates do not describe a144px sheet. */
 if(mps_ping_sheet_frame(x,y,frame,255))return;

 if(p->state==MPS_PING_IDLE || (p->state==MPS_PING_REACHABLE&&p->latency_ms<0)) {
  fep_fill(mps_rect(x+10,y+15,12,2),180,180,175,255);return;
 }
 if(p->state==MPS_PING_UNREACHABLE) {
  for(int i=0;i<10;i++){fep_fill(mps_rect(x+6+i*2,y+6+i*2,2,2),190,90,75,255);fep_fill(mps_rect(x+24-i*2,y+6+i*2,2,2),190,90,75,255);}return;
 }
 if(p->state==MPS_PING_PROBING) {
  for(int i=0;i<2+(int)(t/0.4f)%2;i++)fep_fill(mps_rect(x+6+i*8,y+15,4,4),180,180,175,255);
  return;
 }
 int bars=mps_ping_bars_for_latency(p->latency_ms);
 for(int i=0;i<5;i++)fep_fill(mps_rect(x+2+i*6,y+28-(i+1)*5,4,(i+1)*5),i<bars?180:70,i<bars?180:70,i<bars?175:65,255);
}
static void mps_draw_ping(int x,int y,const struct mps_row_ping* p) {
 mps_draw_ping_at(x,y,p,tick_accum);
}
/* The status icon of the join the connect card is showing (r2, lead:
 * bA-fable-connecting.png / -connect-error.png put it beside the server
 * name). EXISTING art only -- this screen's own reception sheet / shapes.
 * `failed`: the "no answer" mark. Otherwise what the list last measured for
 * the joined row (its bars), and for a row it had not measured yet or a
 * Direct connect the "checking" frames -- never invented bars. */
static struct mps_row_ping mps_join_status(bool failed) {
 struct mps_row_ping p=mps_join_ping;
 if(failed)p.state=MPS_PING_UNREACHABLE;
 else if(!(p.state==MPS_PING_REACHABLE&&p.latency_ms>=0))p.state=MPS_PING_PROBING;
 return p;
}
/* Wave 2 (AUDIT-A "Could not connect": a red X alone vs the approved signal
 * bars with a red X, bA-fable-connect-error.png Q.bars(n = 0)): the failed
 * card draws the sheet's own bars frame with every bar dark -- the one-bar
 * frame multiplied down to the unlit bars' tone -- and the no-answer X over
 * it. EXISTING art only; no new texel. Without a sheet: five dark bars, then
 * the shape X. The Join list's own rows are unchanged. */
#define MPS_FAILED_BARS_FRAME 2
#define MPS_FAILED_BARS_TINT 112
static int mps_join_status_layers(bool failed,int frames[2]) {
 struct mps_row_ping p=mps_join_status(failed);
 if(!failed){frames[0]=mps_ping_frame(&p,0.0F);return 1;}
 frames[0]=MPS_FAILED_BARS_FRAME;frames[1]=mps_ping_frame(&p,0.0F);
 return 2;
}
void screen_mps_draw_join_status(int x,int y,bool failed,float anim_time) {
 struct mps_row_ping p=mps_join_status(failed);
 int frames[2];
 if(mps_join_status_layers(failed,frames)==2) {
  if(!mps_ping_sheet_frame(x,y,frames[0],MPS_FAILED_BARS_TINT))
   for(int i=0;i<5;i++)fep_fill(mps_rect(x+2+i*6,y+28-(i+1)*5,4,(i+1)*5),70,70,65,255);
 }
 mps_draw_ping_at(x,y,&p,anim_time);
}
/* The right-hand side of a server row: what the ping this screen already
 * holds says, else the saved address. Nothing is probed here. */
static const char* mps_row_status(size_t i,bool* warn) {
 const struct mps_row_ping* p=&row_ping[i];
 *warn=p->state==MPS_PING_UNREACHABLE;
 if(*warn)return "No answer";
 if(p->state==MPS_PING_PROBING)return "Checking...";
 /* Formatted when the result was stored (mps_row_status_cache). */
 if(p->state==MPS_PING_REACHABLE&&row_status_text[i][0])return row_status_text[i];
 return servers[i].address;
}
/* Canvas pixels the name and the MOTD line have, from x 112 to 12 short of
 * the right-hand status text, which is `used` PHYSICAL pixels wide. */
static int mps_row_room(int used) { return 572-112-12-used*480/gfx_height(); }
/* Fit row i's MOTD line for the row as it is drawn now. Called when the
 * row's ping result is stored, and by the render only if the canvas height
 * changed since. A row with no MOTD caches the empty string. */
static void mps_motd_refit(size_t i) {
 if(i>=CONFIG_MP_SERVER_LIST_MAX)return;
 const struct mps_row_ping* p=&row_ping[i];
 row_motd_fit[i][0]=0;row_motd_height[i]=gfx_height();
 if(i>=server_count||p->state!=MPS_PING_REACHABLE||!p->has_status)return;
 const char* motd=p->status.motd;
 while(*motd==' ')motd++;
 if(!*motd)return;
 char fit[CONFIG_MP_SERVER_ADDRESS_CAP+4];bool warn;
 fep_text_fit(fit,sizeof(fit),mps_row_status(i,&warn),mps_px(16),mps_px(204));
 int room=mps_row_room(gutil_font_width(fit,mps_px(16)));
 if(room>0)fep_text_fit(row_motd_fit[i],MPS_MOTD_FIT_CAP,motd,mps_px(MPS_MOTD_SIZE),mps_px(room));
 mps_motd_fits++;
}
/* Where row i's MOTD line starts (inside the locked 42-px row: the name moves
 * up to y+5, the line sits at y+24, 12 px high). */
static struct fep_rect mps_motd_at(size_t i) {
 struct fep_rect row=mps_item_rect(i);
 if(!row.w)return row;
 return mps_rect(112,MPS_LIST_Y+(int)(i-mps_scroll)*MPS_LIST_PITCH+24,0,MPS_MOTD_SIZE);
}
static float menu_motion_time;

static void mps_render_main(int width,int height) {
 if(!fep_backdrop_at(width,height,FEP_BACKDROP_WASH_MENU,menu_motion_time,true))gutil_bg();
 int focus=mps_focus_target();
 /* DESIGN-GAPS-2: the play tabs' ONE box (the r20 Load box 42,88 556x330),
  * so nothing moves when the tab changes; the list inside keeps its places */
 struct gutil_button_bounds box=mps_bounds(mps_rect(42,88,556,330));
 gutil_light_card(&box);
 /* Card 04's shared strip: one layout, one draw for Load / Create / Join. */
 struct menu_tab_strip layout;mps_tab_layout(&layout);
 screen_play_tabs_draw(&layout,
  focus>=MPS_TARGET_TAB_LOAD&&focus<=MPS_TARGET_TAB_JOIN?focus-MPS_TARGET_TAB_LOAD:-1);
 box=mps_bounds(mps_rect(54,100,532,MPS_LIST_TITLE_H));
 r20_strip(&box,"Servers",NULL,0,0,0);
 /* Formatted when the name changes, not per frame. */
 static char label[48],label_for[sizeof(username_buf)];
 if(!label[0]||strcmp(label_for,username_buf)) {
  snprintf(label_for,sizeof(label_for),"%s",username_buf);
  snprintf(label,sizeof(label),"Player name: %s...",username_buf[0]?username_buf:"not chosen");
 }
 mps_draw_control(MPS_TARGET_NAME,label,focus);
 for(size_t i=mps_scroll;i<=server_count&&i<mps_scroll+MPS_LIST_ROWS;i++) {
  struct fep_rect r=mps_item_rect(i);
  int y=MPS_LIST_Y+(int)(i-mps_scroll)*MPS_LIST_PITCH;
  if(i==server_count) {
   bool enabled=mps_target_enabled(MPS_BUTTON_ADD),hot=focus==MPS_BUTTON_ADD;
   mps_plate(r,NULL,enabled,hot);
   mps_label(72,y+13,16,496,enabled?"+ Add a server...":"The server list is full",0,!enabled?2:hot?1:MPS_INK_ROW);
   continue;
  }
  bool hot=focus==MPS_TARGET_ROW(i);
  mps_plate(r,NULL,true,hot);
  mps_draw_ping(64,y+5,&row_ping[i]);
  bool warn;
  const char* status=mps_row_status(i,&warn);
  int used=mps_label(368,y+13,16,204,status,2,warn?4:0);
  int room=mps_row_room(used);
  /* The MOTD line: the string cached when the ping result came in. */
  if(row_motd_height[i]!=gfx_height())mps_motd_refit(i);
  bool motd=row_motd_fit[i][0]!=0;
  if(room>0)mps_label(112,y+(motd?5:13),16,room,servers[i].name,0,hot?1:MPS_INK_ROW);
  if(motd) {
   struct fep_rect at=mps_motd_at(i);
   uint8_t grey=hot?0xD0:0xA0;
   gutil_text_rgb(at.x,at.y,row_motd_fit[i],mps_px(MPS_MOTD_SIZE),true,grey,grey,grey);
  }
 }
 if(server_count+1>MPS_LIST_ROWS) {
  /* Where the three visible rows sit in the whole list. */
  int track=MPS_LIST_PITCH*(MPS_LIST_ROWS-1)+42,count=(int)server_count+1;
  fep_fill(mps_rect(587,MPS_LIST_Y,4,track),0x55,0x55,0x55,255);
  fep_fill(mps_rect(587,MPS_LIST_Y+track*(int)mps_scroll/count,4,track*MPS_LIST_ROWS/count),0xFF,0xFF,0xFF,255);
 }
 if(mps_save_failed)mps_label(56,340,14,528,"Couldn't save multiplayer settings",0,3);
 mps_draw_control(MPS_BUTTON_DIRECT,"Direct connect...",focus);
 mps_draw_control(MPS_TARGET_OPTIONS,"Edit server...",focus);
 mps_draw_control(MPS_BUTTON_BACK,"Back",focus);
 struct gutil_hint_row hints;
 if(mps_main_hint_layout(&hints,NULL))gutil_hint_row_draw(&hints);
 mps_draw_pointer();
}

/* ---- The forms (Add / Edit server, Direct connect) and the keyboard ------
 * bAB2-fable-add.png: one card with the fields as rows, Save left and Back
 * right. A on a field opens card 03's keyboard for that field
 * (bAB2-astra-add-typing.png); Done / Back there return to the form.
 * bA-astra-join-name.png: the player name has NO form -- the name screen IS
 * the keyboard, Done saves the name (and resumes the parked join), Back
 * leaves without saving. */
static bool mps_parent_valid(void) {
	if(view == MPS_VIEW_EDIT_NAME) return mps_username_valid(username_edit_buf);
	if(view == MPS_VIEW_DIRECT_CONNECT) return mps_direct_addr_valid();
	return mps_validate_entry(edit_name_buf, edit_addr_buf, NULL);
}
/* Edit server (never Add, never Direct connect) has a third bottom button. */
static bool mps_form_has_remove(void) {
	return view == MPS_VIEW_EDIT_SERVER && !edit_is_new;
}
static bool mps_parent_exists(int target) {
	if(target == SUB_TARGET_REMOVE) return mps_form_has_remove();
	if(target == SUB_TARGET_FIELD_B) return view == MPS_VIEW_EDIT_SERVER;
	return target >= SUB_TARGET_COMMIT && target <= SUB_TARGET_FIELD_A;
}
static bool mps_parent_enabled(int target) {
	return mps_parent_exists(target)
		&& (target != SUB_TARGET_COMMIT || mps_parent_valid())
		&& (target != SUB_TARGET_REMOVE || edit_index < server_count);
}
/* bAB2-fable-add.png: Save left, Back right (260 each). The Edit server form
 * fits "Remove server" between them: 172 | 172 | 172, 6 apart. */
static struct fep_rect mps_parent_rect(int target) {
	if(!mps_parent_exists(target)) return fep_rect(0,0,0,0);
	if(mps_form_has_remove()) {
		if(target == SUB_TARGET_COMMIT) return mps_rect(56,MPS_STRIP_Y,172,40);
		if(target == SUB_TARGET_REMOVE) return mps_rect(234,MPS_STRIP_Y,172,40);
		if(target == SUB_TARGET_CANCEL) return mps_rect(412,MPS_STRIP_Y,172,40);
	}
	if(target == SUB_TARGET_COMMIT) return mps_rect(56,MPS_STRIP_Y,260,40);
	if(target == SUB_TARGET_CANCEL) return mps_rect(324,MPS_STRIP_Y,260,40);
	return mps_rect(56,target == SUB_TARGET_FIELD_B ? 226 : 158,528,38);
}
static void mps_open_field(int field, bool preserve_keyboard) {
	if(view == MPS_VIEW_EDIT_SERVER) mps_edit_server_focus(field);
	snprintf(field_snapshot,sizeof(field_snapshot),"%s",osk.edit.buf);
	if(!preserve_keyboard) {
		char* buf = osk.edit.buf; size_t cap = osk.edit.buf_cap;
		int max = osk.edit.beta_max; bool address = osk.address;
		osk_frontend_reset(&osk,buf,cap,max,0,address);
	}
	field_editor_open = true;
	mps_settle_reset();
	input_text_enable(true);
}
static void mps_close_field(bool cancel) {
	if(cancel) snprintf(osk.edit.buf,osk.edit.buf_cap,"%s",field_snapshot);
	input_text_enable(false);
	field_editor_open = false;
	sub_focus = SUB_TARGET_FIELD_A + (view == MPS_VIEW_EDIT_SERVER ? edit_focus : 0);
	/* Re-arm at the layer boundary: held Done/Cancel cannot act on the form,
	 * and the pointer has to rest on a form control again. */
	sub_seen = sub_connected = false;
	sub_previous_down = sub_blocked = 0;
	mps_settle_reset();
}
static unsigned mps_parent_edges(const struct input_player_frame* owner) {
	static const enum input_button roles[] = {IB_GUI_LEFT,IB_GUI_RIGHT,
		IB_GUI_UP,IB_GUI_DOWN,IB_GUI_CLICK,IB_INVENTORY,IB_HOME};
	if(!owner || !owner->connected) { sub_connected = false; return 0; }
	bool fresh = !sub_seen || !sub_connected || sub_category != (int)owner->category;
	unsigned edges = 0, down = 0;
	for(unsigned i=0;i<sizeof(roles)/sizeof(roles[0]);i++) {
		unsigned bit=1u<<i; bool held=owner->down[roles[i]];
		if(held) down |= bit;
		if(fresh && held) sub_blocked |= bit;
		if(!held) sub_blocked &= ~bit;
		if(owner->pressed[roles[i]] && !(sub_blocked & bit) && !(sub_previous_down & bit)) edges |= bit;
	}
	sub_seen=sub_connected=true; sub_category=owner->category; sub_previous_down=down;
	return edges;
}
static void mps_update_parent(struct screen* s, float dt) {
	(void)s; (void)dt;
	bool was_valid=pointer_available;
	pointer_available=input_pointer(&pointer_x,&pointer_y,&pointer_angle);
	struct input_player_frame scratch;
	const struct input_player_frame* owner=osk_frontend_input_frame(&scratch);
	if(field_editor_open) {
		bool name=view==MPS_VIEW_EDIT_NAME;
		bool rested=osk.rest.valid;
		enum osk_event ev=osk_frontend_update_owned(&osk,gfx_width(),gfx_height(),owner,
			true,pointer_available,pointer_x,pointer_y,true,!name || mps_parent_valid());
		/* THE POINTER RULE, case 4 (r2, Sol R-UI05a P1; as card 04's Rename):
		 * the frame the pointer is LOST ends the one highlight on Back -- it
		 * saves nothing and starts nothing -- never on the commit key, which
		 * on the name screen starts the parked join. Whatever else the frame
		 * carried, a D-pad press included; the keyboard itself already refuses
		 * A on that frame and on the frame the pointer comes back. */
		if(rested && !osk.rest.valid) {
			osk.target=OSK_FRONT_CANCEL;
			osk.origin=GUTIL_MENU_ORIGIN_DEFAULT;
		}
		if(name) {
			/* The name screen is the keyboard: Done saves (and resumes the
			 * parked join), Back abandons it. */
			if(ev==OSK_EV_CANCEL) mps_return_to_main();
			else if(ev==OSK_EV_DONE) mps_try_save_name();
			return;
		}
		if(ev==OSK_EV_CANCEL) mps_close_field(true);
		else if(ev==OSK_EV_DONE) mps_close_field(false);
		else if(ev==OSK_EV_NEXT) {
			if(view==MPS_VIEW_EDIT_SERVER) mps_open_field(!edit_focus,true);
			else mps_close_field(false);
		}
		return;
	}
	unsigned edges=mps_parent_edges(owner);
	bool lost=was_valid && !pointer_available;
	bool nav=!lost && (edges&15)!=0;
	if(nav) {
		bool two=view==MPS_VIEW_EDIT_SERVER;
		bool field=sub_focus==SUB_TARGET_FIELD_A || sub_focus==SUB_TARGET_FIELD_B;
		if(edges&3) {
			/* The bottom row, left to right: Save / Connect, Remove server
			 * (Edit only), Back. LEFT / RIGHT step over a disabled button and
			 * wrap; on a field they do nothing. */
			static const int row[3]={SUB_TARGET_COMMIT,SUB_TARGET_REMOVE,SUB_TARGET_CANCEL};
			int at=-1; for(int i=0;i<3;i++) if(row[i]==sub_focus) at=i;
			for(int i=0;at>=0 && i<3;i++) {
				at=(at+((edges&1)?2:1))%3;
				if(mps_parent_enabled(row[at])) { sub_focus=row[at]; break; }
			}
		} else if(edges&4) {
			sub_focus=!field ? (two?SUB_TARGET_FIELD_B:SUB_TARGET_FIELD_A)
				: sub_focus==SUB_TARGET_FIELD_B ? SUB_TARGET_FIELD_A : SUB_TARGET_CANCEL;
		} else {
			sub_focus=sub_focus==SUB_TARGET_FIELD_A && two ? SUB_TARGET_FIELD_B
				: field ? SUB_TARGET_CANCEL : SUB_TARGET_FIELD_A;
		}
	}
	int hovered=GUTIL_MENU_TARGET_NONE;
	for(int t=SUB_TARGET_COMMIT;pointer_available && t<=SUB_TARGET_LAST;t++)
		if(fep_rect_hit(mps_parent_rect(t),pointer_x,pointer_y)) hovered=t;
	int rest=osk_pointer_rest_step(&sub_rest,pointer_available,hovered);
	/* Connect starts a connection, Save writes the list, Remove server asks
	 * to delete: on every form the frame the pointer is lost ends on Back,
	 * the answer that changes nothing. */
	if(lost) sub_focus=SUB_TARGET_CANCEL;
	if(gutil_menu_pointer_focus(&sub_pointer,pointer_available,pointer_x,pointer_y,nav)
	   && mps_parent_enabled(hovered)) sub_focus=hovered;
	if(view==MPS_VIEW_EDIT_SERVER && (sub_focus==SUB_TARGET_FIELD_A || sub_focus==SUB_TARGET_FIELD_B)
	   && edit_focus!=sub_focus-SUB_TARGET_FIELD_A)
		mps_edit_server_focus(sub_focus-SUB_TARGET_FIELD_A);
	if(nav) return;
	if(edges&16) {
		/* THE POINTER RULE (see the Join list above): the rested control with
		 * the pointer on screen, the D-pad focus with it off screen. */
		int target=rest>=0 ? rest : rest==OSK_REST_DPAD ? sub_focus
			: GUTIL_MENU_TARGET_NONE;
		if(mps_parent_enabled(target)) {
			sub_focus=target;
			audio_play_ui(SOUND_RANDOM_CLICK,1.0F,1.0F);
			if(target==SUB_TARGET_REMOVE) mps_delete_selected();
			else if(target>=SUB_TARGET_FIELD_A) mps_open_field(target-SUB_TARGET_FIELD_A,false);
			else if(target==SUB_TARGET_CANCEL) mps_return_to_main();
			else if(view==MPS_VIEW_DIRECT_CONNECT) mps_try_direct_connect();
			else mps_try_save_server();
		}
		return; /* A shared Activate/Close edge is consumed exactly once. */
	}
	if(edges&96) mps_return_to_main();
}
static void mps_form_field(int target,const char* text,const char* placeholder) {
	struct fep_rect r=mps_parent_rect(target);
	bool hot=sub_focus==target;
	if(hot) fep_widget(r,true); else fep_fill(r,0,0,0,255);
	int font=mps_px(16); char fit[CONFIG_MP_SERVER_ADDRESS_CAP + 4];
	(void)fep_text_fit(fit,sizeof(fit),*text?text:placeholder,font,r.w-mps_px(20));
	uint8_t c=*text?0xFF:0xA0;
	gutil_text_rgb(r.x+mps_px(10),r.y+(r.h-font)/2,fit,font,hot,hot?0xFF:c,hot?0xFF:c,hot?0xA0:c);
}
#define MPS_FORM_TEXT 16
static void mps_render_form(int width,int height) {
	if(!fep_backdrop_at(width,height,FEP_BACKDROP_WASH_MENU,menu_motion_time,true)) gutil_bg();
	bool server=view==MPS_VIEW_EDIT_SERVER;
	struct gutil_button_bounds box=mps_bounds(mps_rect(44,90,552,326));
	gutil_light_card(&box);
	box=mps_bounds(mps_rect(54,100,532,28));
	gutil_title_strip(&box,!server?"Direct connect":edit_is_new?"Add a server":"Edit server");
	/* Wave 2 (AUDIT-A "Add a server: field labels and the two help lines are
	 * drawn smaller than approved"): bAB2-fable-add.png draws them at the
	 * body size, 16 (they were 14). Places unchanged: a label still ends 2
	 * rows above its field. */
	mps_label(56,140,MPS_FORM_TEXT,260,server?"Server name":"Server address",0,3);
	mps_label(324,140,MPS_FORM_TEXT,260,server?"your own name for it":"needed",2,3);
	mps_form_field(SUB_TARGET_FIELD_A,server?edit_name_buf:direct_addr_buf,
		server?"Type a name...":"Type the address...");
	if(server) {
		mps_label(56,208,MPS_FORM_TEXT,260,"Server address",0,3);
		mps_label(324,208,MPS_FORM_TEXT,260,"needed",2,3);
		mps_form_field(SUB_TARGET_FIELD_B,edit_addr_buf,"Type the address...");
	}
	const char* addr=server?edit_addr_buf:direct_addr_buf;
	bool invalid=false;
	if(*addr) {
		char trimmed[CONFIG_MP_SERVER_ADDRESS_CAP],host[MP_ADDRESS_HOST_CAPACITY];
		uint16_t port;
		screen_cworld_java_trim(addr,trimmed,sizeof(trimmed));
		invalid=!mp_address_parse(trimmed,host,sizeof(host),&port) || !host[0];
	}
	int help=server?280:212;
	if(invalid) {
		mps_label(56,help,MPS_FORM_TEXT,528,"That address will not work.",0,3);
		mps_label(56,help+22,MPS_FORM_TEXT,528,"It looks like 192.168.1.20 or mc.example.net",0,3);
	} else {
		mps_label(56,help,MPS_FORM_TEXT,528,"Ask the server owner for the address.",0,3);
		mps_label(56,help+22,MPS_FORM_TEXT,528,"It looks like 192.168.1.20 or mc.example.net",0,3);
	}
	mps_plate(mps_parent_rect(SUB_TARGET_COMMIT),server?"Save server":"Connect",
		mps_parent_enabled(SUB_TARGET_COMMIT),sub_focus==SUB_TARGET_COMMIT);
	if(mps_form_has_remove())
		mps_plate(mps_parent_rect(SUB_TARGET_REMOVE),"Remove server",
			mps_parent_enabled(SUB_TARGET_REMOVE),sub_focus==SUB_TARGET_REMOVE);
	mps_plate(mps_parent_rect(SUB_TARGET_CANCEL),"Back",true,sub_focus==SUB_TARGET_CANCEL);
	mps_hint_row(sub_focus==SUB_TARGET_FIELD_A || sub_focus==SUB_TARGET_FIELD_B?"Type":"Select",false,false,"Back");
}
static void mps_render_field(int width,int height) {
	if(!fep_backdrop_at(width,height,FEP_BACKDROP_WASH_MENU,menu_motion_time,true)) gutil_bg();
	bool name=view==MPS_VIEW_EDIT_NAME;
	struct gutil_button_bounds box=mps_bounds(mps_rect(44,24,552,368));
	gutil_light_card(&box);
	box=mps_bounds(mps_rect(54,32,532,28));
	gutil_title_strip(&box,name?"Choose a player name"
		:osk.address?"Server address":"Server name");
	/* "len / max": formatted when either number changes, not per frame. */
	static char count[32]; static size_t count_len=(size_t)-1,count_cap;
	size_t cap=osk.edit.beta_max>0?(size_t)osk.edit.beta_max:osk.edit.buf_cap-1;
	size_t len=strlen(osk.edit.buf);
	if(len!=count_len || cap!=count_cap) {
		count_len=len; count_cap=cap;
		snprintf(count,sizeof(count),"%u / %u",(unsigned)len,(unsigned)cap);
	}
	mps_label(380,38,16,200,count,2,0);
	struct fep_rect field=mps_rect(56,68,528,44);
	fep_fill(field,0,0,0,255);
	int pad=mps_px(10),font=mps_px(16),cw=mps_px(2);
	size_t start=osk_frontend_reveal(&osk,font,field.w-2*pad-cw);
	int x=field.x+pad,y=field.y+(field.h-font)/2,cx=x;
	gfx_scissor(true,(uint32_t)x,(uint32_t)field.y,(uint32_t)(field.w-2*pad),(uint32_t)field.h);
	gutil_text_rgb(x,y,osk.edit.buf+start,font,false,255,255,255);
	for(size_t i=start;i<osk.caret;i++){char ch[2]={osk.edit.buf[i],0};cx+=gutil_font_width(ch,font);}
	fep_fill(fep_rect(cx,y,cw,font),255,255,160,255); gfx_scissor(false,0,0,0,0);
	const char* note="Your own name for this server.";
	if(name) note="Use letters, numbers or an underscore.";
	else if(osk.address && view==MPS_VIEW_EDIT_SERVER && edit_name_buf[0]) {
		/* Formatted when the server's name changes, not per frame. */
		static char editing[96],editing_for[sizeof(edit_name_buf)];
		if(!editing[0] || strcmp(editing_for,edit_name_buf)) {
			snprintf(editing_for,sizeof(editing_for),"%s",edit_name_buf);
			snprintf(editing,sizeof(editing),"Editing the address for %s",edit_name_buf);
		}
		note=editing;
	} else if(osk.address) note="It looks like 192.168.1.20 or mc.example.net";
	mps_label(56,122,14,528,note,0,3);
	osk_frontend_render(&osk,width,height,!name || mps_parent_valid());
	struct input_player_frame prompts; input_prompt_frame(0,&prompts);
	osk_frontend_hint_row(&osk,&prompts,width,height);
}
static void mps_render_parent(int width,int height) {
	if(field_editor_open) mps_render_field(width,height);
	else mps_render_form(width,height);
	mps_draw_pointer();
}
static void mps_update_edit_name(struct screen* s,float dt){mps_update_parent(s,dt);}
static void mps_update_edit_server(struct screen* s,float dt){mps_update_parent(s,dt);}
static void mps_update_direct_connect(struct screen* s,float dt){mps_update_parent(s,dt);}
static void mps_render_edit_name(int w,int h){mps_render_parent(w,h);}
static void mps_render_edit_server(int w,int h){mps_render_parent(w,h);}
static void mps_render_direct_connect(int w,int h){mps_render_parent(w,h);}

/* ---- Dispatch ------------------------------------------------------------- */

static void screen_mps_update(struct screen* s, float dt) {
	if(dt > 0.0F && view == MPS_VIEW_MAIN) menu_motion_time = fmodf(menu_motion_time + dt, 128.0F);
#ifdef PLATFORM_WII
	mps_ping_poll_bringup();
#endif
	mps_ping_tick();
	switch(view) {
		case MPS_VIEW_MAIN: mps_update_main(s, dt); break;
		case MPS_VIEW_EDIT_NAME: mps_update_edit_name(s, dt); break;
		case MPS_VIEW_EDIT_SERVER: mps_update_edit_server(s, dt); break;
		case MPS_VIEW_DIRECT_CONNECT: mps_update_direct_connect(s, dt); break;
	}
}

static void screen_mps_render2D(struct screen* s, int width, int height) {
	(void)s;
	switch(view) {
		case MPS_VIEW_MAIN: mps_render_main(width, height); break;
		case MPS_VIEW_EDIT_NAME: mps_render_edit_name(width, height); break;
		case MPS_VIEW_EDIT_SERVER:
			mps_render_edit_server(width, height);
			break;
		case MPS_VIEW_DIRECT_CONNECT:
			mps_render_direct_connect(width, height);
			break;
	}
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
void screen_mps_test_reset_servers(void) { server_count = 0; }

size_t screen_mps_test_server_count(void) { return server_count; }

bool screen_mps_test_server(size_t idx, char* name, size_t name_cap,
							char* address, size_t address_cap) {
	if(idx >= server_count)
		return false;
	snprintf(name, name_cap, "%s", servers[idx].name);
	snprintf(address, address_cap, "%s", servers[idx].address);
	return true;
}

bool screen_mps_test_add_server(const char* name, const char* address) {
	return mps_array_add(name, address);
}

bool screen_mps_test_edit_server(size_t idx, const char* name,
								 const char* address) {
	return mps_array_edit(idx, name, address);
}

bool screen_mps_test_delete_server(size_t idx) {
	return mps_array_delete(idx);
}

bool screen_mps_test_username_valid(const char* text) {
	return mps_username_valid(text);
}

/* Join gate probe: install `name` as the current player name and press
 * Join on a throwaway target. Reports whether the name editor opened with
 * the join parked. Only meaningful for a NOT-chosen name -- a chosen one
 * would hand off to the real connect screen. */
bool screen_mps_test_join_gate(const char* name, bool* editor_opened,
							   bool* parked) {
	snprintf(username_buf, sizeof(username_buf), "%s", name ? name : "");
	view = MPS_VIEW_MAIN;
	join_pending = false;
	if(mp_username_chosen(username_buf))
		return false;
	struct config_mp_server target;
	memset(&target, 0, sizeof(target));
	snprintf(target.address, sizeof(target.address), "%s", "127.0.0.1:1");
	mps_activate(&target);
	if(editor_opened)
		*editor_opened = view == MPS_VIEW_EDIT_NAME;
	if(parked)
		*parked = join_pending;
	return true;
}

/* Cancel out of the gate's editor: the parked join must be gone. */
bool screen_mps_test_join_gate_cancel(void) {
	mps_return_to_main();
	return !join_pending && view == MPS_VIEW_MAIN;
}

bool screen_mps_test_parse_ping_response(const uint8_t* data, size_t len,
										 char* motd_out, size_t motd_cap,
										 int32_t* online_out,
										 int32_t* max_out) {
	struct mps_ping_status status;
	bool ok = mps_ping_parse_response(data, len, &status);
	if(ok) {
		if(motd_out)
			snprintf(motd_out, motd_cap, "%s", status.motd);
		if(online_out)
			*online_out = status.online;
		if(max_out)
			*max_out = status.max;
	}
	return ok;
}

int screen_mps_test_ping_bars(int32_t latency_ms) {
	return mps_ping_bars_for_latency(latency_ms);
}

void screen_mps_test_set_ping_cursor(size_t cursor) { ping_cursor = cursor; }

bool screen_mps_test_refresh_enabled(void) {
	return mps_button_enabled(MPS_BUTTON_REFRESH);
}

int screen_mps_test_ping_toctou_decide(bool done_now,
									   bool deadline_now_reached) {
	return (int)mps_ping_toctou_decide(done_now, deadline_now_reached);
}

/* Read-only observation points for tests/test_frontend_no_pointer.c: the
 * viewport offset a page role moves, the row it must not lose, which subview
 * an activation opened, and the join parked behind the name gate -- the one
 * thing that distinguishes Quick Connect (servers[0]) from a Join on the
 * selected row. Nothing here changes state. */
int screen_mps_test_scroll(void) {
 return (int)mps_scroll * mps_px(MPS_LIST_PITCH);
}
size_t screen_mps_test_page(void);
size_t screen_mps_test_page(void) { return mps_scroll; }
/* r2: the commit key's word on the open keyboard, and the frame of the
 * reception sheet the connect card's status icon shows (1 = no answer,
 * 2-6 = bars, 7/8 = checking). Read-only. */
const char* screen_mps_test_editor_done_label(void);
const char* screen_mps_test_editor_done_label(void) { return osk_frontend_done_label(&osk); }
/* Wave 2: the sheet frames the connect card's status icon is made of, in
 * draw order (2 on the failed card: dark bars, then the X). */
int screen_mps_test_join_status_layers(bool failed,int frames[2]);
int screen_mps_test_join_status_layers(bool failed,int frames[2]) {
 return mps_join_status_layers(failed,frames);
}
/* Capture harness only: the Add a server form, with these field texts. */
void screen_mps_test_show_add_form(const char* name,const char* address);
void screen_mps_test_show_add_form(const char* name,const char* address) {
 mps_enter_edit_server(true,0);
 snprintf(edit_name_buf,sizeof(edit_name_buf),"%s",name?name:"");
 snprintf(edit_addr_buf,sizeof(edit_addr_buf),"%s",address?address:"");
}
/* Capture harness only: the form's field keyboard open (0 name, 1 address),
 * and the list as a save leaves it (mps_show_saved, without the disk write). */
void screen_mps_test_open_field(int field);
void screen_mps_test_open_field(int field) { mps_open_field(field ? 1 : 0, false); }
void screen_mps_test_show_saved(size_t row);
void screen_mps_test_show_saved(size_t row) {
 if(row < server_count) mps_show_saved(row);
}
/* MASK (lane 2 osk_key_mask wiring): feed one character to the open editor
 * exactly as a PC keystroke would; returns the editor's buffer after it. */
const char* screen_mps_test_editor_feed(char c);
const char* screen_mps_test_editor_feed(char c) {
	(void)osk_frontend_feed_char(&osk, c);
	return osk.edit.buf;
}
bool screen_mps_test_editor_refuses(char c);
bool screen_mps_test_editor_refuses(char c) {
	return osk.masked && osk_key_mask_refuses(&osk.mask, c);
}
int screen_mps_test_join_status_frame(bool failed);
int screen_mps_test_join_status_frame(bool failed) {
 struct mps_row_ping p=mps_join_status(failed);
 return mps_ping_frame(&p,0.0F);
}
void screen_mps_test_set_row_ping(size_t row,int32_t latency_ms);
void screen_mps_test_set_row_ping(size_t row,int32_t latency_ms) {
 if(row>=CONFIG_MP_SERVER_LIST_MAX)return;
 row_ping[row].state=latency_ms>=0?MPS_PING_REACHABLE:MPS_PING_UNREACHABLE;
 row_ping[row].latency_ms=latency_ms;
 mps_row_status_cache(row);
}
/* r3: how many times a MOTD line was fitted (never per frame), and a ping
 * result stored through the product's own writer. */
unsigned screen_mps_test_motd_fits(void);
unsigned screen_mps_test_motd_fits(void) { return mps_motd_fits; }
void screen_mps_test_set_row_status(size_t row,int32_t latency_ms,const char* motd,int online,int max) {
 struct mps_ping_status st={.online=online,.max=max};
 if(motd)snprintf(st.motd,sizeof(st.motd),"%s",motd);
 mps_row_set_result(row,latency_ms>=0,latency_ms,motd!=NULL,&st);
}

int screen_mps_test_list_bottom(void);
int screen_mps_test_list_bottom(void) { return mps_px(MPS_LIST_Y + MPS_LIST_PITCH * (MPS_LIST_ROWS - 1) + 42); }
bool screen_mps_test_target_rect(int target, struct gutil_button_bounds* out);
bool screen_mps_test_target_rect(int target, struct gutil_button_bounds* out) {
 struct fep_rect r=mps_target_rect(target);
 if(out)*out=(struct gutil_button_bounds){r.x,r.y,r.w,r.h};
 return r.w>0&&r.h>0;
}

size_t screen_mps_test_selection(void) { return gui_selection; }

/* The row widget_slotlist.c's render draws the selection chrome on (A15) --
 * the seen state, next to gui_selection's intended one. */
size_t screen_mps_test_list_selection(void) {
	return slotlist_selected(&server_slots);
}

int screen_mps_test_view(void) { return (int)view; }

/* Where directional focus rests: a MPS_BUTTON_* index, or one of the negative
 * MPS_FOCUS_* ring positions. Read-only. */
int screen_mps_test_focus(void) { return mps_focus; }

/* Whether that resting place is something the player can actually activate --
 * the property review finding M-2 is about. */
bool screen_mps_test_focus_enabled(void) {
	/* The SAME predicate the activation decision is fed, so this hook cannot
	 * describe a different screen than the one that ships. */
	return mps_target_enabled(mps_focus_target());
}

bool screen_mps_test_pending_join(char* address, size_t cap) {
	if(address && cap)
		snprintf(address, cap, "%s", join_pending ? pending_join.address : "");
	return join_pending;
}

/* WHICH row Edit and Delete armed (push-0921 A15). Both read gui_selection at
 * activation time and latch it -- edit_index/edit_is_new for the editor,
 * delete_index for the confirmation -- so these two read-only hooks are what
 * turn "the strip is reachable" into "the strip acts on the row the player
 * selected". The name/address are the editor's own prefilled buffers, i.e.
 * the server the player is about to edit. */
bool screen_mps_test_edit_target(size_t* index, bool* is_new, char* name,
								 size_t name_cap, char* address,
								 size_t address_cap) {
	if(index)
		*index = edit_index;
	if(is_new)
		*is_new = edit_is_new;
	if(name && name_cap)
		snprintf(name, name_cap, "%s", edit_name_buf);
	if(address && address_cap)
		snprintf(address, address_cap, "%s", edit_addr_buf);
	return view == MPS_VIEW_EDIT_SERVER;
}

size_t screen_mps_test_delete_index(void) { return delete_index; }

/* Is the sticky save-failure line up? (A23, review A20-3.) It is the flag the
 * render itself branches on, so a test can state the precondition of the
 * overlap rule -- "the failure line is visible AND the hint is not" -- rather
 * than assuming it. Read-only. */
bool screen_mps_test_save_failed(void) { return mps_save_failed; }

/* THE NAVIGATION HINT as the render draws it (A19) -- same pure decision,
 * same rect function, plus the two edges it must stay between. Read-only. */
static const char* mps_nav_hint(void) { return NULL; }
static int mps_strip_top(int width,int height) {(void)width;(void)height;return mps_px(view==MPS_VIEW_MAIN?MPS_LIST_STRIP_Y:MPS_STRIP_Y);}
bool screen_mps_test_hint(char* text, size_t cap, int* y, int* h,
						  int* list_bottom, int* strip_top) {
	int width = gfx_width(), height = gfx_height();
	const char* hint = mps_nav_hint();
	struct gutil_button_bounds r
		= gutil_menu_nav_hint_rect(width, mps_strip_top(width, height), hint);
	if(text && cap)
		snprintf(text, cap, "%s", hint ? hint : "");
	if(y)
		*y = r.y;
	if(h)
		*h = r.height;
	if(list_bottom)
		*list_bottom = screen_mps_test_list_bottom();
	if(strip_top)
		*strip_top = mps_strip_top(width, height);
	return hint != NULL && r.width > 0;
}

/* D3: parent field focus and the bound draft move together on a focus-only
 * press; activating the focused field opens the editor. These observers read
 * that production state without simulating input or opening a field. */
/* Append inside the existing CAVEWII_CLIENT_INTERFACE_TEST block. Read-only.
 * Targets: Commit=1, Back=2, first field=3, address field in Add/Edit=4. */
bool screen_mps_test_editor_open(void) { return field_editor_open; }
int screen_mps_test_parent_focus(void) { return sub_focus; }
bool screen_mps_test_parent_rect(int target, struct gutil_button_bounds* out) {
	if(!out || view==MPS_VIEW_MAIN || !mps_parent_exists(target)) return false;
	struct fep_rect r=mps_parent_rect(target);
	*out=(struct gutil_button_bounds){.x=r.x,.y=r.y,.width=r.w,.height=r.h};
	return true;
}
int screen_mps_test_editor_target(void) { return osk.target; }
size_t screen_mps_test_editor_caret(void) { return osk.caret; }

int screen_mps_test_edit_field(void) { return edit_focus; }

bool screen_mps_test_osk_writes_address(void) {
	return osk.edit.buf == edit_addr_buf;
}

static void mps_test_wait_ms(unsigned ms) {
	ptime_t until = time_add_ms(time_get(), ms);
	while(!time_reached(time_get(), until)) {
		/* Busy-wait avoids pulling thread_msleep into stubbed frontend tests. */
	}
}

static void* mps_test_slow_worker(void* user) {
	struct mps_ping_handoff* h = user;
	thread_msleep(2);
	thread_mutex_lock(&h->lock);
	h->done = true;
	thread_mutex_unlock(&h->lock);
	mps_ping_handoff_unref(h);
	return NULL;
}

void screen_mps_test_ping_reap_stress(unsigned cycles, uint32_t* out_reclaimed,
									  uint32_t* out_overflow,
									  uint32_t* out_active) {
	/* Drain any prior state cleanly before measuring. */
	screen_mps_ping_reap_poll(true);
	uint32_t before_reclaimed = s_ping_reap_reclaimed;
	uint32_t before_overflow = s_ping_reap_overflow_leaked;
	for(unsigned i = 0; i < cycles; i++) {
		/* Audit 2026-12-04 §5: previous busy-wait mps_test_wait_ms(8) starved
		 * worker scheduling under ctest -j4, causing real ring overflow=2.
		 * Yield via thread_msleep and wait for a ring slot when half full. */
		ptime_t slot_deadline = time_add_ms(time_get(), 5000);
		for(;;) {
			screen_mps_ping_reap_poll(false);
			uint32_t cur_active = 0;
			for(size_t s = 0; s < MPS_PING_REAP_SLOTS; s++)
				if(s_ping_reap[s].active)
					cur_active++;
			if(cur_active < MPS_PING_REAP_SLOTS / 2u
			   || time_reached(time_get(), slot_deadline))
				break;
			thread_msleep(1);
		}
		struct mps_ping_handoff* h = calloc(1, sizeof(*h));
		bool ok = h && thread_mutex_init(&h->lock);
		assert(ok);
		h->refs = 2;
		h->abandoned = true;
		struct thread t = {0};
		ok = thread_spawn_disposable(&t, mps_test_slow_worker, h, 32);
		assert(ok);
		mps_ping_park_for_reap(&t, h);
	}
	ptime_t deadline = time_add_ms(time_get(), 5000);
	uint32_t active = 0;
	for(;;) {
		screen_mps_ping_reap_poll(false);
		active = 0;
		for(size_t i = 0; i < MPS_PING_REAP_SLOTS; i++)
			if(s_ping_reap[i].active)
				active++;
		if(active == 0 || time_reached(time_get(), deadline))
			break;
		thread_msleep(1);
	}
	if(out_reclaimed)
		*out_reclaimed = s_ping_reap_reclaimed - before_reclaimed;
	if(out_overflow)
		*out_overflow = s_ping_reap_overflow_leaked - before_overflow;
	if(out_active)
		*out_active = active;
}

struct mps_test_park_ctx {
	struct mps_ping_handoff* handoff;
	void* (*entry)(void* user);
	void* user;
};

static void* mps_test_park_trampoline(void* arg) {
	struct mps_test_park_ctx* ctx = arg;
	struct mps_ping_handoff* h = ctx->handoff;
	void* (*entry)(void*) = ctx->entry;
	void* user = ctx->user;
	free(ctx);
	if(entry)
		entry(user);
	thread_mutex_lock(&h->lock);
	h->done = true;
	thread_mutex_unlock(&h->lock);
	mps_ping_handoff_unref(h);
	return NULL;
}

void screen_mps_test_park_worker(void* (*entry)(void* user), void* user,
								 bool wait_until_done) {
	struct mps_ping_handoff* h = calloc(1, sizeof(*h));
	assert(h && thread_mutex_init(&h->lock));
	h->refs = 2;
	h->abandoned = true;
	struct mps_test_park_ctx* ctx = calloc(1, sizeof(*ctx));
	assert(ctx);
	ctx->handoff = h;
	ctx->entry = entry;
	ctx->user = user;
	struct thread t = {0};
	assert(thread_spawn_disposable(&t, mps_test_park_trampoline, ctx, 32));
	if(wait_until_done) {
		ptime_t deadline = time_add_ms(time_get(), 5000);
		for(;;) {
			bool done;
			thread_mutex_lock(&h->lock);
			done = h->done;
			thread_mutex_unlock(&h->lock);
			if(done || time_reached(time_get(), deadline))
				break;
			mps_test_wait_ms(1);
		}
	}
	mps_ping_park_for_reap(&t, h);
}

void screen_mps_test_set_clock_fn(int64_t (*now_ms_fn)(void* user), void* user) {
	s_test_ping_clock_base = time_get();
	s_test_ping_clock_fn = now_ms_fn;
	s_test_ping_clock_user = user;
}

void screen_mps_test_set_socket_ops(
	const struct screen_mps_test_socket_ops* ops) {
	if(ops) {
		s_test_sock_ops = *ops;
		s_test_sock_ops_active = true;
	} else {
		memset(&s_test_sock_ops, 0, sizeof(s_test_sock_ops));
		s_test_sock_ops_active = false;
	}
}

void screen_mps_test_set_ping_net_ready(bool ready) { ping_net_ready = ready; }

void screen_mps_test_ping_reset_sweep(void) { mps_ping_reset_sweep(); }

void screen_mps_test_ping_tick(void) { mps_ping_tick(); }

void screen_mps_test_ping_reset_counters(void) {
	s_ping_reap_reclaimed = 0;
	s_ping_reap_overflow_leaked = 0;
}

void screen_mps_test_ping_counters(uint32_t* active, uint32_t* reclaimed,
								   uint32_t* overflow, size_t* cursor,
								   bool* in_flight) {
	uint32_t act = 0;
	for(size_t i = 0; i < MPS_PING_REAP_SLOTS; i++)
		if(s_ping_reap[i].active)
			act++;
	if(active)
		*active = act;
	if(reclaimed)
		*reclaimed = s_ping_reap_reclaimed;
	if(overflow)
		*overflow = s_ping_reap_overflow_leaked;
	if(cursor)
		*cursor = ping_cursor;
	if(in_flight)
		*in_flight = ping_in_flight;
}

bool screen_mps_test_row_ping(size_t idx, int* state, int32_t* latency_ms,
							  bool* has_status, char* motd_out, size_t motd_cap,
							  int32_t* online_out, int32_t* max_out,
							  char* status_text_out, size_t status_text_cap,
							  char* motd_fit_out, size_t motd_fit_cap) {
	if(idx >= server_count)
		return false;
	if(state)
		*state = (int)row_ping[idx].state;
	if(latency_ms)
		*latency_ms = row_ping[idx].latency_ms;
	if(has_status)
		*has_status = row_ping[idx].has_status;
	if(motd_out && motd_cap)
		snprintf(motd_out, motd_cap, "%s",
				 row_ping[idx].has_status ? row_ping[idx].status.motd : "");
	if(online_out)
		*online_out = row_ping[idx].has_status ? row_ping[idx].status.online : -1;
	if(max_out)
		*max_out = row_ping[idx].has_status ? row_ping[idx].status.max : -1;
	if(status_text_out && status_text_cap)
		snprintf(status_text_out, status_text_cap, "%s", row_status_text[idx]);
	if(motd_fit_out && motd_fit_cap)
		snprintf(motd_fit_out, motd_fit_cap, "%s", row_motd_fit[idx]);
	return true;
}
#endif

struct screen screen_multiplayer_setup_impl = {
	.reset = mps_reset,
	.update = screen_mps_update,
	.render2D = screen_mps_render2D,
	.render3D = NULL,
	.render_world = false,
};

#else /* !CAVEWII_MP_CLIENT */

/* No MP client on this platform; the symbol exists so main.c's registration
 * line can take its address unconditionally (same shape as
 * screen_multiplayer_connect_impl's own #else half). */
bool screen_mps_ping_reap_poll(bool blocking_shutdown) {
	(void)blocking_shutdown;
	return true;
}
struct screen screen_multiplayer_setup_impl = {0};

#endif
