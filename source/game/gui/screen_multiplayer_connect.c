/*
	Copyright (c) 2026 CaveWii_v2 contributors

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
*/

/* Interim title-screen path (plan docs/mp_online_client_plan_2026-08-15.md
 * section 3.3): the minimal connecting/cancel/error screen. Reused pattern:
 * screen_load_world.c's progress screen, whose gstate.world_loaded /
 * world_switch_pending / world_load_failed trio it also watches, since
 * server_remote publishes world install through the SAME CRPCs
 * server_local does [plan 3.1].
 *
 * PC-only (server_remote is PC-only for this milestone -- S5 ports the Wii
 * transport). The whole real implementation below is compiled out under a
 * non-PLATFORM_PC build; screen_multiplayer_connect_impl still exists there
 * (inert, NULL callbacks) so main.c's registration line has something to
 * take the address of on every platform, but it is never wired up
 * (screen_multiplayer_connect stays NULL -- see screen.c) so screen_title.c
 * never reaches it. */

#include "screen.h"
/* Above the gate on purpose: server_remote.h defines CAVEWII_MP_CLIENT. */
#include "../../network/server_remote.h"

#ifdef CAVEWII_MP_CLIENT

#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <math.h>
#include <string.h>

#include "../../config.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../platform/audio.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/input_glyph.h"
#include "frontend_presentation.h"
#include "widget_osk.h" /* osk_pointer_rest_step: the pointer rule's memory */
#include "play_session.h"
#include "../game_state.h"
#include "../../network/mp_codec.h"
#include "../../network/client_interface.h" // clin_send_unload_world (chip-B retry sender)
#include "../../network/mp_session.h"
#include "../../network/server_interface.h"
#ifdef PLATFORM_WII
#include "../../platform/wii/net_bringup.h"
#endif

/* MPC_BRINGUP is Wii-only in practice (PC's WSAStartup is instant): the
 * console may not have an IP yet (~25s DHCP settle), and main.c's 15s
 * provider-swap deadline must NOT start until the connect request is
 * actually queued -- so bring-up runs BEFORE mp_session_request_connect
 * [S5 design doc section 2c, option 1]. */
enum mpc_state { MPC_BRINGUP, MPC_CONNECTING, MPC_ERROR };

static enum mpc_state mpc_state;
static char mpc_target[MP_ADDRESS_HOST_CAPACITY + 8]; /* "host:port" display */
static char mpc_error[256];
static bool mpc_ever_played;
/* The error page was entered from the mid-play disconnect latch (kick or drop
 * while in the world): title it "Disconnected", not a join failure. */
static bool mpc_disconnected_in_play;
static uint32_t mpc_baseline_generation;
static bool pointer_available;
static float pointer_x, pointer_y, pointer_angle;
/* Directional focus on the MPC_ERROR page: row 0 = Retry, row 1 = Back to
 * Join. Retry used to require `hover`, i.e. a pointer -- so on a Classic or
 * a GameCube pad a transient drop was a dead end (Astra Lane A item 1). */
static int mpc_focus;
static size_t mpc_reason_page, mpc_reason_lines;
static uint16_t mpc_reason_offsets[256], mpc_reason_lengths[256];
static char mpc_display_target[sizeof(mpc_target)];
static enum server_remote_state mpc_remote_stage;

/* The highlight follows a MOVING pointer (gutil_menu_pointer_focus), and a
 * direction press moves it. What a press DOES is the pointer rule below. */
static struct gutil_menu_focus mpc_pointer_focus;
static bool mpc_pointer_owns;
/* UI card 05, THE POINTER RULE (maintainer, cards 01-03): with the pointer on
 * screen, A acts only on the button the pointer has rested on for a full
 * frame -- never the D-pad's highlight, nothing over blank space or the hint
 * row, nothing on the frame the pointer is lost or comes back. With the
 * pointer off screen, D-pad + A. This is the rule's memory. */
static struct osk_pointer_rest mpc_rest;
/* S4 disconnect UX: a mid-play kick/drop arrives from main.c's teardown seam
 * via screen_multiplayer_connect_show_disconnected BEFORE screen_set runs
 * this screen's reset -- the latch makes that reset display the reason
 * instead of immediately starting a fresh connect.
 *
 * The latch itself lives in gstate (remote_disconnect_requested/_reason,
 * game_state.h) rather than as a static here: screen_load_world.c's remote
 * stall/give-up escape hatch (task_db613f13) needs to arm this SAME latch
 * from the shared engine object pool, which deliberately does not link this
 * TU (CMakeLists.txt's CAVEX_MP_SOURCES comment -- keeps the socket
 * provider out of every unrelated PC unit test's link), so it cannot call
 * screen_multiplayer_connect_show_disconnected() below directly. It instead
 * writes gstate.remote_disconnect_requested/_reason itself and swaps
 * screens through the shared screen_multiplayer_connect POINTER (screen.h),
 * the exact same indirection screen_title.c already uses to reach this
 * screen from the shared pool. Both paths land here in mpc_reset(). */

void screen_multiplayer_connect_show_disconnected(const char* reason,
												  uint32_t kind) {
	snprintf(gstate.remote_disconnect_reason,
			sizeof(gstate.remote_disconnect_reason), "%s",
			(reason && reason[0]) ? reason : "Connection lost");
	gstate.remote_disconnect_kind = kind;
	gstate.remote_disconnect_requested = true;
	screen_set(&screen_multiplayer_connect_impl);
}

const char* screen_multiplayer_connect_error(void) {
	return (mpc_state == MPC_ERROR && mpc_error[0]) ? mpc_error : NULL;
}

/* The approved 640x480 composition; one geometry drives ink and hit tests. */
static int mpc_px(int v) { return v * gfx_height() / 480; }
static struct fep_rect mpc_rect(int x, int y, int w, int h) {
	return fep_rect((gfx_width() - mpc_px(640)) / 2 + mpc_px(x),
		mpc_px(y), mpc_px(w), mpc_px(h));
}
/* Fit a word-wrapped line, splitting long tokens instead of hiding them.
 * Source offsets retain every non-whitespace byte of the bounded native reason. */
/* Reason lines one error page shows. */
#define MPC_REASON_ROWS 3
static size_t mpc_line_end(const char* text, size_t start, int size, int room) {
	char probe[256];
	size_t end = start, space = start;
	while(text[end] && end - start + 1 < sizeof(probe)) {
		if(text[end] == '\n') return end;
		probe[end - start] = text[end]; probe[end - start + 1] = 0;
		if(gutil_font_width(probe, size) > room) break;
		if(isspace((unsigned char)text[end])) space = end;
		end++;
	}
	if(!text[end] || text[end] == '\n') return end;
	return space > start ? space : end > start ? end : start + 1;
}
static void mpc_layout_reason(void) {
	size_t at = 0;
	mpc_reason_lines = 0;
	while(mpc_error[at]) {
		while(isspace((unsigned char)mpc_error[at])) at++;
		if(!mpc_error[at]) break;
		size_t end = mpc_line_end(mpc_error, at, mpc_px(16), mpc_px(432));
		mpc_reason_offsets[mpc_reason_lines] = (uint16_t)at;
		mpc_reason_lengths[mpc_reason_lines++] = (uint16_t)(end - at);
		at = end;
	}
	if(mpc_reason_lines == 0) {
		mpc_reason_offsets[0] = mpc_reason_lengths[0] = 0;
		mpc_reason_lines = 1;
	}
	size_t pages = (mpc_reason_lines + MPC_REASON_ROWS - 1) / MPC_REASON_ROWS;
	if(mpc_reason_page >= pages) mpc_reason_page = pages - 1;
}
static size_t mpc_reason_pages(void) {
	return (mpc_reason_lines + MPC_REASON_ROWS - 1) / MPC_REASON_ROWS;
}
/* UI card 05 (bA-fable-connecting.png / -connect-error.png): one card,
 * 90,134 460x212 (wave 2: the picture's own box, small(title, 212) at
 * 460 wide; it was 92,135 456x208). Connecting has ONE button, Cancel (id 0, full width); the
 * error page has Try again (0) left and Back (1) right. A long reason is
 * paged with -/+ only; the old Previous / Next buttons (ids 2, 3) are gone. */
static struct fep_rect mpc_target_rect(int target) {
	if(mpc_state != MPC_ERROR) return target == 0 ? mpc_rect(104,292,432,40) : fep_rect(0,0,0,0);
	switch(target) {
	case 0: return mpc_rect(104,292,212,40);
	case 1: return mpc_rect(324,292,212,40);
	default: return fep_rect(0,0,0,0);
	}
}
static bool mpc_target_enabled(int target) {
	return target == 0 || (target == 1 && mpc_state == MPC_ERROR);
}
static void mpc_return_to_join(void) {
	mpc_error[0] = '\0';
	mpc_state = MPC_BRINGUP;
	(void)play_session_set_tab(PLAY_TAB_JOIN);
	screen_set(screen_multiplayer_setup ? screen_multiplayer_setup : &screen_title);
}
static void mpc_remember_target_label(void) {
	const char* address = config_read_string(&gstate.config_user, "mp.server", "");
	const char* name = play_session_server_name();
	const char* label = name[0] && !strcmp(address, play_session_server_address()) ? name : address;
	if(!label[0] || (label == address && strlen(label) > 44)) label = "Direct connection";
	snprintf(mpc_display_target, sizeof(mpc_display_target), "%s", label);
	snprintf(gstate.mp_server_label, sizeof(gstate.mp_server_label), "%s",
			 mpc_display_target); /* LEAVE-CONFIRM: "Leave game?" names it */
}

static void mpc_begin_connect(void);

/* THE ONLY WAY INTO THE ERROR PAGE: MPC_ERROR is reached by in-place state
 * changes from nine places (the mid-play disconnect handoff inside mpc_reset,
 * four validation/queue failures in mpc_begin_connect, four outcomes in
 * mpc_update) and none of them runs a second reset(). The page opens with the
 * highlight on Try again; the pointer has to rest on a button again before A
 * acts on it. */
static void mpc_enter_error(void) {
	mpc_state = MPC_ERROR;
	mpc_focus = 0;
	mpc_reason_page = 0;
	mpc_rest = (struct osk_pointer_rest) {0};
	mpc_layout_reason();
}

/* UI05-ERRWORDS (DESIGN-LOCK: plain player words only). Real Wii
 * (J/wii/UIINTEG2W-RESULT.md row uiw2d_cf) showed the raw socket line
 * "connect -116 to 192.168.4.27:25599" as the reason. The page now shows
 * one short plain line; the raw text goes to stderr here and, unchanged, to
 * the heartbeat's mp_end_reason (main.c copies status.reason itself), so
 * diagnosis keeps every byte. Presentation only: the protocol, the
 * mp_end latch and the transport are untouched.
 *
 * r2 (Astra R-ERRWORDS): the words are chosen by the failure's KIND, never by
 * guessing from the text. The kind is server_remote_status::mp_end (carried
 * through the mid-play latch as gstate.remote_disconnect_kind): 1 = the
 * server's Packet255, whose text is the server's own words and is shown
 * (cleaned, bounded) whatever it starts with; every other code is this
 * client's own transport text, mapped to a plain line, and anything not
 * mapped is the generic line. MPC_DISCONNECT_LOCAL is a plain line this
 * client wrote for the player (screen_load_world.c's stall/ceiling). */
enum mpc_reason_from {
	MPC_FROM_REMOTE,  /* pre-play failure read from server_remote's status */
	MPC_FROM_PLAY,    /* mid-play latch (main.c / screen_load_world.c) */
	MPC_FROM_NETWORK, /* Wii network bring-up failed */
	MPC_FROM_QUEUE,   /* main() dropped the queued connect request */
};
/* Wave 2 (AUDIT-A "Could not connect": one line vs the approved two): the
 * locked bA-fable-connect-error.png words, two lines (the '\n' is a line
 * break for mpc_layout_reason). */
static const char MPC_WORDS_NO_ANSWER[]
	= "The server did not answer.\nIt may be off, or the address is wrong.";
static const char MPC_WORDS_REFUSED[] = "The server refused the connection.";
static const char MPC_WORDS_NO_ADDRESS[] = "Can't find that server address.";
static const char MPC_WORDS_GENERIC[] = "Couldn't connect to the server.";
static const char MPC_WORDS_CLOSED[] = "The server closed the connection.";
static const char MPC_WORDS_LOST[] = "The connection to the server was lost.";
static const char MPC_WORDS_NETWORK[] = "The Wii couldn't connect to the network.";
static const char MPC_WORDS_ONLINE[]
	= "This server needs an online account login, which isn't supported.";
static const char MPC_WORDS_TOO_BIG[] = "This server's world is too big for the Wii.";
/* Beta's Packet255 reason limit [Packet255KickDisconnect.readPacketData:
 * the reason string is read with a limit of 100]: a kick text is shown up to 100 bytes. */
#define MPC_KICK_TEXT_MAX 100

/* The client's OWN texts that name a specific cause (consulted only for a
 * non-kick kind, where every byte was written by this client). */
static const struct {
	const char* prefix;
	const char* words;
} mpc_own_texts[] = {
	{"hostname lookup failed", MPC_WORDS_NO_ADDRESS}, /* wii net_socket.c */
	{"empty host", MPC_WORDS_NO_ADDRESS},
	{"connect failed or timed out", MPC_WORDS_NO_ANSWER}, /* pc net_socket.c */
	{"online-mode authentication is unsupported", MPC_WORDS_ONLINE},
	{"this server's world does not fit this console", MPC_WORDS_TOO_BIG},
};

/* A transport failure's plain words; NULL = none specific (generic). */
static const char* mpc_transport_words(const char* raw) {
	/* wii/net_socket.c's "connect <IOS result> to a.b.c.d:port". The numbers
	 * are devkitPPC newlib's errno values (sys/errno.h), the table the Wii
	 * connector's -ETIMEDOUT and IOS results use; only the Wii prints this. */
	if(!strncmp(raw, "connect ", 8)) {
		char* end;
		long code = strtol(raw + 8, &end, 10);
		if(end != raw + 8 && (*end == '\0' || *end == ' ')) {
			/* Magnitude without negating LONG_MIN (strtol clamps). */
			switch(code < 0 ? 0UL - (unsigned long)code : (unsigned long)code) {
			case 116: return MPC_WORDS_NO_ANSWER;  /* ETIMEDOUT */
			case 111: return MPC_WORDS_REFUSED;    /* ECONNREFUSED */
			case 114:                              /* ENETUNREACH */
			case 115:                              /* ENETDOWN */
			case 117:                              /* EHOSTDOWN */
			case 118: return MPC_WORDS_NO_ADDRESS; /* EHOSTUNREACH */
			default: return NULL;
			}
		}
	}
	for(size_t i = 0; i < sizeof(mpc_own_texts) / sizeof(mpc_own_texts[0]); i++) {
		size_t n = strlen(mpc_own_texts[i].prefix);
		if(!strncmp(raw, mpc_own_texts[i].prefix, n))
			return mpc_own_texts[i].words;
	}
	return NULL;
}

/* Text shown as written (a server's kick, or our own plain line): control
 * bytes become spaces (line breaks stay, the layout wraps on them), ends
 * trimmed, at most `max` bytes. Colour codes (0xA7) stay: gutil_text renders
 * them as Beta's FontRenderer does. False when nothing is left. */
static bool mpc_shown_text(const char* raw, size_t max, char* out, size_t cap) {
	while(*raw == ' ' || (*raw > 0 && *raw < 0x20)) raw++;
	if(cap > max + 1) cap = max + 1;
	size_t n = 0;
	for(; *raw && n + 1 < cap; raw++) {
		unsigned char c = (unsigned char)*raw;
		out[n++] = (c == '\n' || (c >= 0x20 && c != 0x7F)) ? (char)c : ' ';
	}
	while(n > 0 && isspace((unsigned char)out[n - 1])) n--;
	out[n] = '\0';
	return n > 0;
}

static void mpc_player_reason(enum mpc_reason_from from, uint32_t kind,
							  const char* raw, char* out, size_t cap) {
	const char* words;
	bool in_play = from == MPC_FROM_PLAY;
	if(!raw) raw = "";
	if(from == MPC_FROM_NETWORK) {
		snprintf(out, cap, "%s", MPC_WORDS_NETWORK);
		return;
	}
	if(from == MPC_FROM_QUEUE) {
		snprintf(out, cap, "%s", MPC_WORDS_GENERIC);
		return;
	}
	switch(kind) {
	case 1u: /* Packet255: the server's own words [NetClientHandler.java:307
			  * shows the kick packet's reason]. Our two placeholders for
			  * an empty / undecodable reason are exact strings. */
		if(strcmp(raw, "kicked by the server (no reason given)")
		   && strcmp(raw, "invalid disconnect reason encoding")
		   && mpc_shown_text(raw, MPC_KICK_TEXT_MAX, out, cap))
			return;
		words = MPC_WORDS_CLOSED;
		break;
	case 2u: words = MPC_WORDS_CLOSED; break; /* the server closed the socket */
	case MPC_DISCONNECT_LOCAL:
		if(mpc_shown_text(raw, sizeof(mpc_error) - 1, out, cap)) return;
		words = MPC_WORDS_LOST;
		break;
	default: /* 3 recv, 4 connect, 5 capacity, 6 protocol, 7 send, 0 unknown */
		words = mpc_transport_words(raw);
		if(!words) words = in_play ? MPC_WORDS_LOST : MPC_WORDS_GENERIC;
		break;
	}
	snprintf(out, cap, "%s", words);
}

/* Every failure that carries a raw reason enters the error page here. */
static void mpc_fail(enum mpc_reason_from from, uint32_t kind, const char* raw) {
	fprintf(stderr, "[mpc] failure from %d kind %u: %s\n", (int)from,
			(unsigned)kind, raw ? raw : "");
	mpc_player_reason(from, kind, raw, mpc_error, sizeof(mpc_error));
	mpc_enter_error();
}

static void mpc_reset(struct screen* s, int width, int height) {
	(void)s;
	(void)width;
	(void)height;
	if(gstate.players[0].local_player)
		gstate.players[0].local_player->data.local_player.capture_input = false;
	input_pointer_enable(true);
	pointer_available = false;
	mpc_focus = 0;
	mpc_pointer_focus = (struct gutil_menu_focus) {0};
	mpc_pointer_owns = false;
	mpc_rest = (struct osk_pointer_rest) {0};
	mpc_ever_played = false;
	mpc_disconnected_in_play = false;
	mpc_error[0] = '\0';
	mpc_remote_stage = REMOTE_CONNECTING;
	mpc_remember_target_label();

	/* Mid-play disconnect handoff (see the latch comment above): display the
	 * reason, do NOT start a connect. Retry clears the latch and falls
	 * through to the normal connect path on the next reset. */
	if(gstate.remote_disconnect_requested) {
		gstate.remote_disconnect_requested = false;
		mpc_fail(MPC_FROM_PLAY, gstate.remote_disconnect_kind,
				 gstate.remote_disconnect_reason);
		mpc_disconnected_in_play = true;
		/* Keep mpc_target in sync for the Retry path's display. */
		const char* server_cfg_display
			= config_read_string(&gstate.config_user, "mp.server", "");
		snprintf(mpc_target, sizeof(mpc_target), "%s", server_cfg_display);
		return;
	}

#ifdef PLATFORM_WII
	/* Gate the connect (and with it the provider-swap 15s clock) behind a
	 * live IP. Re-request is idempotent; after a FAILED verdict the Retry
	 * path re-enters here and restarts the ladder. */
	if(net_bringup_status(NULL, 0) != NET_BRINGUP_READY) {
		net_bringup_request();
		const char* server_cfg_display
			= config_read_string(&gstate.config_user, "mp.server", "");
		snprintf(mpc_target, sizeof(mpc_target), "%s", server_cfg_display);
		mpc_state = MPC_BRINGUP;
		return;
	}
#endif
	mpc_begin_connect();
}

/* The config-driven connect path (mp.server/mp.username, exactly the PC
 * flow): parse, validate, queue the request, enter MPC_CONNECTING. On Wii
 * this runs only once net_bringup reports READY (see mpc_reset/mpc_update)
 * so the provider-swap deadline downstream of the queued request can never
 * race DHCP. */
static void mpc_begin_connect(void) {
	const char* server_cfg
		= config_read_string(&gstate.config_user, "mp.server", "");
	const char* username
		= config_read_string(&gstate.config_user, "mp.username", "");
	/* No join without a chosen name (mp_codec.h mp_username_chosen): the
	 * setup screen's gate normally catches this first; a hand-edited
	 * config or a legacy "CaveWii" default lands here with a visible
	 * reason, never a silent join under a bot-looking name. */
	if(!mp_username_chosen(username)) {
		snprintf(mpc_error, sizeof(mpc_error),
				"Choose a player name in Multiplayer first");
		mpc_enter_error();
		return;
	}

	char host[MP_ADDRESS_HOST_CAPACITY];
	uint16_t port;
	if(!mp_address_parse(server_cfg, host, sizeof(host), &port)
	   || host[0] == '\0') {
		snprintf(mpc_error, sizeof(mpc_error),
				"That server address isn't valid: \"%s\"", server_cfg);
		mpc_enter_error();
		return;
	}
	/* Packet1's 16-code-unit login maximum is stricter than Packet2's
	 * handshake -- rejecting here at connect time (visible error, no
	 * crash) instead of letting the handshake succeed and the login fail
	 * mid-connect. [740c583 Packet1Login.readPacketData] */
	if(!mp_login_username_valid(username)) {
		snprintf(mpc_error, sizeof(mpc_error),
				"The player name \"%s\" is too long (16 letters at most)",
				username);
		mpc_enter_error();
		return;
	}

	if(port == 25565)
		snprintf(mpc_target, sizeof(mpc_target), "%s", host);
	else
		snprintf(mpc_target, sizeof(mpc_target), "%s:%u", host,
				(unsigned)port);

	struct server_remote_status status;
	struct server_remote* remote = mp_session_remote();
	if(remote)
		server_remote_get_status(remote, &status);
	else
		memset(&status, 0, sizeof(status));
	mpc_baseline_generation = status.generation;
	/* Discard any stale drop notice from a PREVIOUS visit so it cannot
	 * insta-error this fresh attempt (re-review finding 3 wiring). */
	(void)mp_session_take_drop_notice(NULL, 0);

	if(!mp_session_request_connect(host, port, username)) {
		snprintf(mpc_error, sizeof(mpc_error),
				"Could not start connecting to %s", mpc_target);
		mpc_enter_error();
		return;
	}
	mpc_state = MPC_CONNECTING;
}

static float menu_motion_time;

static void mpc_update(struct screen* s, float dt) {
	if(dt > 0.0F && mpc_state != MPC_ERROR) menu_motion_time = fmodf(menu_motion_time + dt, 128.0F);
	(void)s;
	if(mpc_state == MPC_ERROR) mpc_layout_reason();
	bool was_valid = pointer_available;
	pointer_available = input_pointer(&pointer_x, &pointer_y, &pointer_angle);
	/* The frame the pointer is lost carries no direction, and on the error
	 * page it ends on Back -- the answer that starts nothing. */
	bool lost = was_valid && !pointer_available;
	bool up = input_pressed(IB_GUI_UP), down = input_pressed(IB_GUI_DOWN);
	bool left = input_pressed(IB_GUI_LEFT), right = input_pressed(IB_GUI_RIGHT);
	bool previous = input_pressed(IB_GUI_PREVIOUS), next = input_pressed(IB_GUI_PAGE);
	bool navigating = !lost && mpc_state == MPC_ERROR
		&& (up || down || left || right || previous || next);
	mpc_pointer_owns = gutil_menu_pointer_focus(&mpc_pointer_focus,
		pointer_available, pointer_x, pointer_y, navigating);
	int hovered = GUTIL_MENU_TARGET_NONE;
	for(int i = 0; pointer_available && i < 2; i++) {
		if(fep_rect_hit(mpc_target_rect(i), pointer_x, pointer_y)) { hovered = i; break; }
	}
	int rest = osk_pointer_rest_step(&mpc_rest, pointer_available, hovered);
	if(lost && mpc_state == MPC_ERROR) mpc_focus = 1;
	if(mpc_pointer_owns && hovered >= 0) mpc_focus = hovered;
	if(navigating) {
		if(previous && !next && mpc_reason_page > 0) mpc_reason_page--;
		if(next && !previous && mpc_reason_page + 1 < mpc_reason_pages()) mpc_reason_page++;
		if((up && !down) || (left && !right)) mpc_focus = 0;
		if((down && !up) || (right && !left)) mpc_focus = 1;
	}
	bool click = input_pressed(IB_GUI_CLICK);
	/* The pointer rule: the rested button with the pointer on screen, the
	 * highlighted one with it off screen; a frame that also carries a
	 * direction acts on nothing (R-B). A press that did nothing is still
	 * consumed (R-C). */
	int act = GUTIL_MENU_TARGET_NONE;
	if(click && !navigating) {
		int target = rest >= 0 ? rest : rest == OSK_REST_DPAD ? mpc_focus
			: GUTIL_MENU_TARGET_NONE;
		if(mpc_target_enabled(target)) act = mpc_focus = target;
	}
	if(click && act == GUTIL_MENU_TARGET_NONE) return;
	if(mpc_state == MPC_ERROR) {
		if(act != GUTIL_MENU_TARGET_NONE) {
			audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
			/* Try again re-enters the connect path for the SAME saved
			 * mp.server / mp.username; Back leaves. */
			if(act == 0) mpc_reset(s, gfx_width(), gfx_height());
			else { mp_session_cancel_pending(); mpc_return_to_join(); }
			return;
		}
		if(input_pressed(IB_INVENTORY) || input_pressed(IB_HOME) || input_pressed(IB_GUI_CLICK_ALT)) {
			audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
			mp_session_cancel_pending(); mpc_return_to_join();
		}
		return;
	}
	bool back = act == 0
		|| input_pressed(IB_INVENTORY) || input_pressed(IB_HOME) || input_pressed(IB_GUI_CLICK_ALT);
	if(back) {
		audio_play_ui(SOUND_RANDOM_CLICK, 1.0F, 1.0F);
		/* Finding 3: a request reset() queued but main() has not drained yet
		 * must die with this screen -- otherwise it fires later, teardown
		 * and all, with no connect UI showing. */
		mp_session_cancel_pending();
#ifdef PLATFORM_WII
		if(mpc_state == MPC_BRINGUP)
			net_bringup_cancel(); /* advisory; the ladder stops next check */
#endif
		if(mpc_state == MPC_CONNECTING) {
			/* Same boundary-local RPC screen_pause.c's "quit to title" and
			 * screen_death.c already use [plan 6.2]: server_remote's
			 * remote_process_srpc handles SRPC_UNLOAD_WORLD unconditionally,
			 * even mid-connect, and main()'s pump loop resumes server_local
			 * once teardown completes. */
			/* Via the retry-latched sender (chip-B pattern, 2026-08-31): a
			 * saturated lifecycle reserve must delay this unload, never drop
			 * it -- clin_update retries until accepted. */
			clin_send_unload_world();
		}
		mpc_return_to_join();
		return;
	}

#ifdef PLATFORM_WII
	if(mpc_state == MPC_BRINGUP) {
		char bringup_error[96];
		enum net_bringup_state nbs
			= net_bringup_status(bringup_error, sizeof(bringup_error));
		if(nbs == NET_BRINGUP_READY) {
			mpc_begin_connect(); /* swap clock starts only from here on */
		} else if(nbs == NET_BRINGUP_FAILED) {
			mpc_fail(MPC_FROM_NETWORK, 0, bringup_error[0] ? bringup_error
								: "network bring-up failed");
		}
		return;
	}
#endif

	if(mpc_state != MPC_CONNECTING)
		return;

	struct server_remote* remote = mp_session_remote();
	if(!remote) {
		mpc_fail(MPC_FROM_QUEUE, 0, "Multiplayer session unavailable");
		return;
	}
	struct server_remote_status status;
	server_remote_get_status(remote, &status);

	/* main()'s loop has not drained/started our request yet this frame
	 * (mp_session_request_connect merely queued it) -- generation is still
	 * whatever it was before reset() asked. Wait rather than misreading a
	 * stale REMOTE_DISCONNECTED as "the new attempt already failed". */
	{
		/* Re-review finding 3: if main() consumed-and-DROPPED our request
		 * (provider busy), the generation never moves -- without this poll
		 * the screen spun "Connecting..." forever with no error and no
		 * timeout. */
		char drop_reason[64];
		if(mp_session_take_drop_notice(drop_reason, sizeof(drop_reason))) {
			mpc_fail(MPC_FROM_QUEUE, 0, drop_reason);
			return;
		}
		if(status.generation == mpc_baseline_generation) return;
	}

	mpc_remote_stage = status.state;
	if(status.state == REMOTE_PLAY)
		mpc_ever_played = true;

	/* Mirrors screen_load_world.c's own transition exactly: server_remote
	 * publishes world install through the same CRPCs server_local does. */
	if(mpc_ever_played && gstate.world_loaded && !gstate.world_switch_pending
	   && !gstate.world_load_failed) {
		screen_set(&screen_ingame);
		return;
	}

	if(status.state == REMOTE_DISCONNECTED) {
		/* Fell back to disconnected without ever completing the world
		 * install above: report why. status.reason carries Packet255's
		 * kick text verbatim, or server_remote's own connect-failure
		 * message (DNS/refused/etc). [plan section 5 Packet255]
		 * UI05-ERRWORDS: shown as plain words (mpc_player_reason); the
		 * raw text stays in the log and the heartbeat's mp_end_reason. */
		mpc_fail(MPC_FROM_REMOTE, status.mp_end, status.reason);
	}
}

static void mpc_text(int x, int y, int size, int room, const char* text, bool right) {
	char fit[256]; fep_text_fit(fit, sizeof(fit), text, mpc_px(size), mpc_px(room));
	struct fep_rect r = mpc_rect(x,y,room,0);
	uint8_t ink[3];
	gutil_card_ink(53, ink); /* the card ink follows the pack's box */
	gutil_text_rgb(right ? r.x + r.w - gutil_font_width(fit,mpc_px(size)) : r.x,
		r.y,fit,mpc_px(size),false,ink[0],ink[1],ink[2]);
}
/* ONE highlight: the pack's Beta button row, blue with yellow ink when
 * focused (gutil_menu_row_draw's look), drawn at the rectangle the pointer
 * hit-tests. No glyph inside the button: the roles are in the hint row. */
static void mpc_draw_button(int target, const char* text) {
	struct fep_rect r = mpc_target_rect(target);
	bool hot = mpc_focus == target;
	fep_widget(r,hot);
	int font = mpc_px(16);
	char fitted[64];
	fep_text_fit(fitted,sizeof(fitted),text,font,r.w-mpc_px(16));
	gutil_text_rgb(r.x+(r.w-gutil_font_width(fitted,font))/2,r.y+(r.h-font)/2,fitted,font,true,
		hot?0xFF:0xE0,hot?0xFF:0xE0,hot?0xA0:0xE0);
}
/* The REAL stage, as one of three steps: 1 reaching the server (on Wii the
 * network bring-up comes first), 2 the Beta handshake and login, 3 the world
 * arriving. Read from the connection's own state; nothing is estimated. */
static int mpc_stage_step(void) {
	if(mpc_state == MPC_BRINGUP) return 1;
	switch(mpc_remote_stage) {
	case REMOTE_HANDSHAKE_SENT: case REMOTE_LOGIN_SENT: return 2;
	case REMOTE_PLAY: case REMOTE_KICKED: case REMOTE_CLOSING: return 3;
	default: return 1;
	}
}
static const char* mpc_stage_label(void) {
	/* Formatted (and mp.username read) when the stage changes, not per frame. */
	static char label[96];
	static int label_state = -1, label_stage = -1;
	if(label[0] && label_state == (int)mpc_state
	   && label_stage == (int)mpc_remote_stage)
		return label;
	label_state = (int)mpc_state;
	label_stage = (int)mpc_remote_stage;
	const char* what = "Finding the server";
	if(mpc_state == MPC_BRINGUP) what = "Starting the network";
	else switch(mpc_remote_stage) {
	case REMOTE_HANDSHAKE_SENT: what = "Waiting for the server"; break;
	case REMOTE_LOGIN_SENT: {
		static char login[64];
		snprintf(login, sizeof(login), "Logging in as %.16s",
			config_read_string(&gstate.config_user, "mp.username", ""));
		what = login;
		break;
	}
	case REMOTE_PLAY: what = "Loading the world"; break;
	case REMOTE_KICKED: case REMOTE_CLOSING: what = "Closing the connection"; break;
	default: break;
	}
	snprintf(label, sizeof(label), "Step %d of 3: %s", mpc_stage_step(), what);
	return label;
}
/* A kick/drop during play keeps the server's own reason (Packet255 text, e.g.
 * a plugin's "Login Timeout") under "Disconnected", as Beta titles a kick:
 * [NetClientHandler.java:307 "new GuiConnectFailed("disconnect.disconnected",
 * "disconnect.genericReason", new Object[]{var1.reason})"]. Only a session
 * that never reached the world says it could not connect. */
static const char* mpc_error_title(void) {
	return mpc_disconnected_in_play ? "Disconnected" : "Can't connect";
}
/* The card 01 locked hint row in the safe rectangle (x32-607, y24-455):
 * Move / Select / Back on the error page (plus Page while the reason has more
 * than one page), Move / Select / Cancel while connecting (r3, Astra
 * R-UI05b: the locked bA-fable-connecting.png shows the Move legend there
 * too). Cancel stops the job, Back leaves. Drawn only; the pointer never acts
 * on it. One layout for the draw and the test observer. */
static bool mpc_hint_layout(struct gutil_hint_row* row) {
	struct input_player_frame prompts;
	input_prompt_frame(0, &prompts);
	bool one = prompts.glyphs[IB_GUI_UP] == prompts.glyphs[IB_GUI_DOWN]
		&& prompts.glyphs[IB_GUI_UP] == prompts.glyphs[IB_GUI_LEFT]
		&& prompts.glyphs[IB_GUI_UP] == prompts.glyphs[IB_GUI_RIGHT];
	bool error = mpc_state == MPC_ERROR;
	struct gutil_hint_item items[4];
	int n = 0;
	items[n++] = (struct gutil_hint_item) {{IB_GUI_LEFT, IB_GUI_UP}, one ? 1 : 2, "Move", 0, false};
	items[n++] = (struct gutil_hint_item) {{IB_GUI_CLICK}, 1, "Select", 3, false};
	if(error && mpc_reason_pages() > 1)
		items[n++] = (struct gutil_hint_item) {{IB_GUI_PREVIOUS, IB_GUI_PAGE}, 2, "Page", 2, false};
	items[n++] = (struct gutil_hint_item) {{IB_INVENTORY}, 1, error ? "Back" : "Cancel", 0, true};
	struct fep_rect safe = mpc_rect(32,24,576,432);
	return gutil_hint_row_layout_locked(&prompts,
			(struct gutil_button_bounds) {safe.x,safe.y,safe.w,safe.h}, false,
			GUTIL_HINT_ALIGN_CENTRE,items,n,1u << 0,row);
}
static void mpc_hint_row(void) {
	struct gutil_hint_row row;
	if(mpc_hint_layout(&row))
		gutil_hint_row_draw(&row);
}
/* The status icon sits where the name used to start; the name follows it. */
#define MPC_ICON_X 104
#define MPC_ICON_Y 182
#define MPC_NAME_X 144
/* Wave 2: the reason lines of bA-fable-connect-error.png (y+90, y+114 of the
 * box at 134): first line 224, 24 apart. */
#define MPC_REASON_Y 224
#define MPC_REASON_PITCH 24
#define MPC_CARD_X 90
#define MPC_CARD_Y 134
#define MPC_CARD_W 460
#define MPC_CARD_H 212
static void mpc_render2D(struct screen* s, int width, int height) {
	(void)s;
	bool error = mpc_state == MPC_ERROR;
	if(!fep_backdrop_at(width, height, FEP_BACKDROP_WASH_MENU, menu_motion_time, !error)) gutil_bg();
	struct fep_rect card = mpc_rect(MPC_CARD_X,MPC_CARD_Y,MPC_CARD_W,MPC_CARD_H);
	gutil_light_card(&(struct gutil_button_bounds) {card.x,card.y,card.w,card.h});
	struct fep_rect strip = mpc_rect(MPC_CARD_X+10,MPC_CARD_Y+10,MPC_CARD_W-20,30);
	gutil_title_strip(&(struct gutil_button_bounds) {strip.x,strip.y,strip.w,strip.h},
		error ? mpc_error_title() : "Connecting");
	/* The status icon, then the saved name or the short direct address
	 * (r2, lead: as bA-fable-connecting.png / -connect-error.png). The icon is
	 * the Join list's own art: its bars for this server while connecting, the
	 * "no answer" mark once the attempt has failed or the session dropped. */
	screen_mps_draw_join_status(MPC_ICON_X,MPC_ICON_Y,error,menu_motion_time);
	mpc_text(MPC_NAME_X,190,16,(error && mpc_reason_pages() > 1 ? 340 : 432)-(MPC_NAME_X-104),
		mpc_display_target,false);
	if(error) {
		mpc_layout_reason();
		for(size_t row = 0; row < MPC_REASON_ROWS
				&& mpc_reason_page*MPC_REASON_ROWS+row < mpc_reason_lines; row++) {
			size_t line = mpc_reason_page*MPC_REASON_ROWS+row, len = mpc_reason_lengths[line];
			char text[256]; memcpy(text,mpc_error+mpc_reason_offsets[line],len); text[len]=0;
			mpc_text(104,MPC_REASON_Y+(int)row*MPC_REASON_PITCH,16,432,text,false);
		}
		if(mpc_reason_pages() > 1) {
			/* Formatted when the page or the page count changes. */
			static char count[32]; static size_t count_page = (size_t)-1, count_pages;
			if(count_page != mpc_reason_page || count_pages != mpc_reason_pages()) {
				count_page = mpc_reason_page; count_pages = mpc_reason_pages();
				snprintf(count,sizeof(count),"%u / %u",(unsigned)count_page+1,(unsigned)count_pages);
			}
			mpc_text(452,190,16,84,count,true);
		}
		mpc_draw_button(0,"Try again"); mpc_draw_button(1,"Back");
	} else {
		mpc_text(104,220,16,432,mpc_stage_label(),false);
		/* The step bar: one third per REAL stage, drawn to the middle of the
		 * stage it is in. Never a percentage or claimed work. */
		struct fep_rect bar = mpc_rect(106,252,428,16);
		fep_fill(bar,0,0,0,255);
		fep_fill(fep_rect(bar.x+mpc_px(2),bar.y+mpc_px(2),bar.w-mpc_px(4),bar.h-mpc_px(4)),0x8B,0x8B,0x8B,255);
		fep_fill(fep_rect(bar.x+mpc_px(2),bar.y+mpc_px(2),
			(bar.w-mpc_px(4))*(2*mpc_stage_step()-1)/6,bar.h-mpc_px(4)),0x80,0xFF,0x80,255);
		mpc_draw_button(0,"Cancel");
	}
	mpc_hint_row();
	if(pointer_available) {
		gfx_bind_texture(&texture_pointer);
		gutil_texquad_rt_any(pointer_x,pointer_y,glm_rad(pointer_angle),0,0,256,256,mpc_px(48),mpc_px(48));
	}
}

#ifdef CAVEWII_CLIENT_INTERFACE_TEST
/* Read-only: which page this screen is on. tests/test_frontend_no_pointer.c
 * needs it to prove the ERROR page's Retry re-enters the connect path rather
 * than leaving the screen. Changes nothing. */
int screen_mpc_test_state(void) { return (int)mpc_state; }

/* Which error-page row directional focus rests on: 0 = Retry, 1 = Back. */
int screen_mpc_test_focus(void) { return mpc_focus; }
size_t screen_mpc_test_reason_page(void) { return mpc_reason_page; }
size_t screen_mpc_test_reason_pages(void) { mpc_layout_reason(); return mpc_reason_pages(); }
bool screen_mpc_test_target_rect(int target, struct gutil_button_bounds* out) {
	struct fep_rect r = mpc_target_rect(target);
	if(out) *out = (struct gutil_button_bounds) {r.x,r.y,r.w,r.h};
	return r.w > 0 && r.h > 0;
}
const char* screen_mpc_test_target_label(void) { return mpc_display_target; }
/* r2: where the status icon and the name beside it are drawn (canvas px
 * scaled like every other rectangle here). */
/* Wave 2: the card, and the reason lines' first top and pitch, as
 * mpc_render2D draws them (canvas units). */
void screen_mpc_test_card_layout(struct gutil_button_bounds* card, int* reason_y,
								 int* reason_pitch);
void screen_mpc_test_card_layout(struct gutil_button_bounds* card, int* reason_y,
								 int* reason_pitch) {
	*card = (struct gutil_button_bounds) {MPC_CARD_X, MPC_CARD_Y, MPC_CARD_W,
										  MPC_CARD_H};
	*reason_y = MPC_REASON_Y;
	*reason_pitch = MPC_REASON_PITCH;
}
void screen_mpc_test_status_layout(struct gutil_button_bounds* icon, int* name_x) {
	struct fep_rect r = mpc_rect(MPC_ICON_X,MPC_ICON_Y,32,32);
	if(icon) *icon = (struct gutil_button_bounds) {r.x,r.y,r.w,r.h};
	if(name_x) *name_x = mpc_rect(MPC_NAME_X,190,0,0).x;
}
const char* screen_mpc_test_stage_label(void) { return mpc_stage_label(); }
/* Capture harness only (tests/capture_ui_screens.c): put the card in one
 * state with these words, without starting a connect. */
void screen_mpc_test_show(bool error, const char* target, const char* reason);
void screen_mpc_test_show(bool error, const char* target, const char* reason) {
	snprintf(mpc_display_target, sizeof(mpc_display_target), "%s",
			 target ? target : "");
	mpc_disconnected_in_play = false;
	pointer_available = false;
	mpc_focus = 0;
	if(error) {
		snprintf(mpc_error, sizeof(mpc_error), "%s", reason ? reason : "");
		mpc_enter_error();
	} else {
		mpc_state = MPC_CONNECTING;
		mpc_remote_stage = REMOTE_LOGIN_SENT;
	}
}
/* The no-answer words as the page shows them (two lines). */
const char* screen_mpc_test_no_answer_words(void);
const char* screen_mpc_test_no_answer_words(void) { return MPC_WORDS_NO_ANSWER; }
const char* screen_mpc_test_error_title(void) { return mpc_error_title(); }
bool screen_mpc_test_reason_line(size_t line, char* out, size_t capacity) {
	mpc_layout_reason();
	if(line >= mpc_reason_lines || !out || capacity == 0) return false;
	size_t len = mpc_reason_lengths[line];
	if(len >= capacity) len = capacity - 1;
	memcpy(out,mpc_error+mpc_reason_offsets[line],len); out[len]=0;
	return true;
}

/* Put the screen on a given page. The rig doubles mp_session_request_connect
 * to fail, so MPC_CONNECTING -- whose Cancel review A6-2 is about -- is
 * otherwise unreachable headlessly. The error page goes through
 * mpc_enter_error, the one way the product enters it. */
void screen_mpc_test_set_state(int state) {
	if((enum mpc_state)state == MPC_ERROR) {
		mpc_enter_error();
		return;
	}
	mpc_state = (enum mpc_state)state;
}
#endif

struct screen screen_multiplayer_connect_impl = {
	.reset = mpc_reset,
	.update = mpc_update,
	.render2D = mpc_render2D,
	.render3D = NULL,
	.render_world = false,
};

#else /* !CAVEWII_MP_CLIENT */

/* No MP client on this platform; the symbol exists so main.c's
 * registration line can take its address unconditionally. */
struct screen screen_multiplayer_connect_impl = {0};

const char* screen_multiplayer_connect_error(void) {
	return NULL;
}

#endif
