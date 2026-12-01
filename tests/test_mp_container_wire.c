/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * DESIGN-BUILD 11-22 R3.3 (lane 1): the r20 / r21 split containers at PACKET
 * level. The relocated cells of the split chest, Large Chest, furnace and
 * dispenser are pressed -- the pointer at the centre of the cell's rect taken
 * from the layout, and the D-pad + A -- through the real container_compact
 * step, container_menu_send, server_remote and mp_codec, and a loopback
 * socket peer (tests/support/mp_loopback_peer.h, the fixture of
 * test_mp_s0_env.c) reads the bytes the client puts on the wire.
 *
 * Expected bytes are hand-built here from the Beta 1.7.3 decompile (740c583),
 * never from mp_encode_* output:
 *   Packet102WindowClick  0x66: window i8, slot i16, button i8, action i16,
 *                         shift bool, item (id i16 = -1, or id, count i8,
 *                         damage i16). The item is the clicked slot's stack
 *                         BEFORE the click (Container.slotClick's return), so
 *                         putting a held stack on an empty slot sends -1.
 *   Packet106Transaction  0x6A: window i8, action i16, accepted bool. A
 *                         refusal is answered by the client with the same
 *                         packet, accepted = true
 *                         (NetClientHandler.handleTransaction).
 *   Packet101CloseWindow  0x65: window i8.
 *   action numbers: Container.getNextTransactionID -- the first click of a
 *                         window is 1, then +1 per click.
 *   slot ids (Beta numbering): chest storage 0..26, bag 27..53, hotbar
 *                         54..62; Large Chest storage 0..53 (half 2 = 27..53),
 *                         bag 54..80, hotbar 81..89; furnace input 0, fuel 1,
 *                         output 2, bag 3..29, hotbar 30..38; dispenser 0..8,
 *                         bag 9..35, hotbar 36..44.
 *
 * Per window, at 640 and 802 wide, in the UPPER (player 1) and LOWER
 * (player 2) pane layouts: each listed cell is picked and put back (two
 * clicks, both asserted byte for byte); then, once per window: D-pad + A;
 * the Large Chest's half flip sends nothing and its second half sends
 * 27..53; a press between the boxes, on a title, on the name strip sends
 * nothing; quick move (shift = 1) from storage and from the bag; a REFUSED
 * click: the client's own 0x6A reply, the window equal to the peer's 0x68
 * afterwards, the cursor the server's, and the next click on the next
 * action number; Close sends 0x65.
 *
 * The split CREATIVE picker's Inventory box (r24 opt-notab: armour column,
 * bag, own hotbar row) is the real window 0, so its relocated cells are
 * pressed the same way through creative_picker_update: the 0x66 carries
 * window 0 and Beta's player-inventory slot ids -- armour 5..8 (helmet,
 * chestplate, leggings, boots), bag 9..35, hotbar 36..44 -- at 640 and 802,
 * in both pane halves, by pointer and by D-pad + A; Take and To inventory
 * (CavEX-only, local authority) put NOTHING on the wire; Close is 0x65 for
 * window 0. Creative is never offered in a remote session (the picker
 * closes at once and sends nothing: asserted here too); the test turns the
 * remote flag off only to drive the box's cells against the socket.
 *
 * The SURVIVAL personal inventory (window 0 through the crafting station,
 * recipe_browser) is run_survival below: split and full screen, the craft
 * result slot 0 included.
 *
 * Review round 1: D-pad + A, quick move and the refusals run in EVERY layout
 * (640 / 802 x P1 / P2), not only at 640 / P2. */
#include "network/mp_codec.h"
#include "network/client_interface.h"
#include "network/mp_session.h"
#include "network/server_interface.h"
#include "network/server_remote.h"
#include "game/client_session.h"
#include "game/gui/screen.h"
#include "game/gui/container_compact.h"
#include "game/gui/container_menu.h"
#include "game/gui/screen_creative_picker.h"
#include "game/gui/recipe_browser.h"
#include "platform/input.h"
#include "block/blocks.h"
#include "game/game_state.h"
#include "item/items.h"
#include "particle.h"
#include "platform/net_socket.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "world.h"

#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "support/mp_loopback_peer.h"

#define WINDOW 5
static uint8_t win = WINDOW; /* the window the helpers below talk about (0: the creative case) */
static int failures;
#define CHECK(cond, ...) \
	do { \
		if(!(cond)) { \
			if(failures < 40) { \
				printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
				printf(__VA_ARGS__); \
				printf("\n"); \
			} \
			failures++; \
		} \
	} while(0)

struct kind {
	const char* name;
	uint8_t wire_type; /* Packet100OpenWindow inventoryType: 0 chest, 2 furnace, 3 dispenser */
	uint8_t storage;
	const char* title;
	enum window_type type;
	size_t asserted[8]; /* the R2.4 table's slot ids */
	size_t asserted_count;
};
static const struct kind kinds[] = {
	{"chest", 0, 27, "Chest", WINDOW_TYPE_CHEST, {0, 26, 27, 53, 54, 62}, 6},
	{"Large Chest", 0, 54, "Large chest", WINDOW_TYPE_CHEST, {0, 26, 54, 80, 81, 89}, 6},
	{"furnace", 2, 3, "Furnace", WINDOW_TYPE_FURNACE, {0, 1, 2, 3, 29, 30, 38}, 7},
	{"dispenser", 3, 9, "Trap", WINDOW_TYPE_DISPENSER, {0, 4, 8, 9, 35, 36, 44}, 7},
};

/* The peer's two authoritative snapshots: A (after open), B (after a
 * refusal). Every slot holds a stack so each click names an item. */
static struct item_data snapshot_item(int which, size_t slot) {
	return which == 0
		? (struct item_data) {.id = 1, .count = (uint8_t)(1 + slot % 60)}	/* stone */
		: (struct item_data) {.id = 4, .count = (uint8_t)(2 + slot % 30)}; /* cobblestone */
}
static size_t put_stack(uint8_t* p, const struct item_data* item) {
	if(!item) {
		put_i16(p, -1);
		return 2;
	}
	put_i16(p, (int16_t)item->id);
	p[2] = item->count;
	put_i16(p + 3, (int16_t)item->durability);
	return 5;
}

struct fixture {
	SOCKET listener, peer;
	const struct kind* kind;
	atomic_bool ready, failed;
};
static bool peer_send_items(SOCKET peer, const struct kind* k, int which) {
	uint8_t packet[4 + 90 * 5];
	size_t off = 0, count = (size_t)k->storage + 36;
	packet[off++] = 0x68; /* Packet104WindowItems */
	packet[off++] = WINDOW;
	put_i16(packet + off, (int16_t)count);
	off += 2;
	for(size_t slot = 0; slot < count; slot++) {
		struct item_data item = snapshot_item(which, slot);
		off += put_stack(packet + off, &item);
	}
	return socket_write_fragmented(peer, packet, off);
}
static void* peer_open_entry(void* user) {
	struct fixture* f = user;
	f->peer = accept(f->listener, NULL, NULL);
	if(f->peer == INVALID_SOCKET) {
		atomic_store(&f->failed, true);
		return NULL;
	}
	static const uint8_t login_response[]
		= {0x01, 0,0,0,0x2A, 0,0, 0,0,0,0,0,0,0x27,0x0F, 0};
	uint8_t input[8];
	uint8_t open_window[32];
	size_t n = 0, title = strlen(f->kind->title);
	open_window[n++] = 0x64; /* Packet100OpenWindow */
	open_window[n++] = WINDOW;
	open_window[n++] = f->kind->wire_type;
	put_i16(open_window + n, (int16_t)title);
	n += 2;
	memcpy(open_window + n, f->kind->title, title);
	n += title;
	open_window[n++] = f->kind->storage;
	if(!peer_login(f->peer) || !socket_write_fragmented(f->peer, login_response, sizeof(login_response))
	   || !socket_read_exact(f->peer, input, 1) || input[0] != 0x00
	   || !socket_write_fragmented(f->peer, open_window, n)
	   || !peer_send_items(f->peer, f->kind, 0))
		atomic_store(&f->failed, true);
	atomic_store(&f->ready, true);
	return NULL;
}

/* ---- the client side, driven from this thread --------------------------- */
static struct server_remote remote;
static SOCKET peer;
static void pump(void) {
	server_remote_pump(&remote);
	clin_update();
}
static void peer_timeout(unsigned ms) {
#ifdef _WIN32
	DWORD value = ms;
	setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, (const char*)&value, sizeof(value));
#else
	struct timeval value = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
	setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, &value, sizeof(value));
#endif
}
/* `n` bytes from the client, pumping it meanwhile. False after `budget_ms`. */
static bool peer_read(uint8_t* out, size_t n, unsigned budget_ms) {
	size_t have = 0;
	for(unsigned spent = 0; have < n && spent < budget_ms; spent += 2) {
		pump();
		int got = recv(peer, (char*)out + have, (int)(n - have), 0);
		if(got > 0)
			have += (size_t)got;
		else if(got == 0)
			return false;
	}
	return have == n;
}
/* One client packet (keep-alives skipped): 0x66, 0x6A or 0x65. Returns its
 * length, 0 when nothing arrives inside `budget_ms`. */
static size_t peer_packet(uint8_t* out, unsigned budget_ms) {
	do {
		if(!peer_read(out, 1, budget_ms))
			return 0;
	} while(out[0] == 0x00);
	if(out[0] == 0x66) {
		if(!peer_read(out + 1, 9, 2000))
			return 0;
		if(!(out[8] == 0xFF && out[9] == 0xFF) && !peer_read(out + 10, 3, 2000))
			return 0;
		return out[8] == 0xFF && out[9] == 0xFF ? 10 : 13;
	}
	if(out[0] == 0x6A)
		return peer_read(out + 1, 4, 2000) ? 5 : 0;
	if(out[0] == 0x65)
		return peer_read(out + 1, 1, 2000) ? 2 : 0;
	return 1; /* an unexpected packet id: reported by the caller's compare */
}
static void hex(char* text, size_t cap, const uint8_t* bytes, size_t n) {
	size_t at = 0;
	text[0] = 0;
	for(size_t k = 0; k < n && at + 4 < cap; k++)
		at += (size_t)snprintf(text + at, cap - at, "%02X ", bytes[k]);
}
static bool expect_bytes(const char* what, const uint8_t* want, size_t n) {
	uint8_t got[16] = {0};
	size_t len = peer_packet(got, 5000);
	bool ok = len == n && !memcmp(got, want, n);
	if(!ok) {
		char a[64], b[64];
		hex(a, sizeof a, got, len);
		hex(b, sizeof b, want, n);
		CHECK(false, "%s: the wire has [%s] (%u bytes), Beta sends [%s]", what, a, (unsigned)len, b);
	}
	return ok;
}
static uint16_t action; /* the last action number this window used */
/* The 0x66 Beta sends for a click on `slot` holding `item` (NULL = empty). */
static bool expect_click(const char* what, size_t slot, bool shift, const struct item_data* item) {
	uint8_t want[13] = {0x66, win, (uint8_t)(slot >> 8), (uint8_t)slot, 0};
	action++;
	put_i16(want + 5, (int16_t)action);
	want[7] = shift ? 1 : 0;
	size_t n = 8 + put_stack(want + 8, item);
	return expect_bytes(what, want, n);
}
static void peer_transaction(bool accepted) {
	uint8_t reply[5] = {0x6A, win, (uint8_t)(action >> 8), (uint8_t)action, accepted ? 1 : 0};
	assert(socket_write_fragmented(peer, reply, sizeof reply));
}
static struct window_container* wc(void) { return gstate.players[0].windows[win]; }
static bool settled(void) {
	return !windowc_actions_pending(wc()) && !wc()->correction_pending
		&& !wc()->transaction_reply_pending && !wc()->quick_pending;
}
static void wait_settled(const char* what) {
	bool ok = false;
	for(unsigned ms = 0; ms < 5000 && !(ok = settled()); ms++) {
		pump();
		thread_msleep(1);
	}
	CHECK(ok, "%s: the window never settled (pending %d, correction %d, reply %d, quick %d)", what,
		  windowc_actions_pending(wc()), wc()->correction_pending, wc()->transaction_reply_pending, wc()->quick_pending);
}

/* What a Beta server does after it refuses a click, or to correct a client
 * (EntityPlayerMP.updateCraftingInventory): the whole window (Packet104),
 * then the cursor (Packet103 window -1, slot -1). Waits until the client
 * shows exactly that. */
static const struct kind* current;
static void peer_resync(int which, const char* what) {
	static const uint8_t cursor_empty[] = {0x67, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
	assert(peer_send_items(peer, current, which));
	assert(socket_write_fragmented(peer, cursor_empty, sizeof cursor_empty));
	size_t count = (size_t)current->storage + 36;
	bool same = false;
	for(unsigned ms = 0; ms < 5000 && !same; ms++) {
		pump();
		same = settled() && !inventory_get_picked_item(windowc_get_latest(wc()), NULL);
		for(size_t slot = 0; slot < count && same; slot++) {
			struct item_data got = {0}, want = snapshot_item(which, slot);
			same = inventory_get_slot(windowc_get_latest(wc()), slot, &got) && got.id == want.id
				&& got.count == want.count && got.durability == 0;
		}
		thread_msleep(1);
	}
	CHECK(same, "%s %s: after the server's window + cursor the client does not show them", current->name, what);
}

static struct container_compact view;
static bool step(struct container_input in) {
	return container_compact_step(&view, wc(), WINDOW, &in, 1.0F / 60.0F, container_menu_send, NULL);
}
static const struct container_slot* cell_of(size_t wire) {
	for(size_t k = 0; k < view.count; k++)
		if(view.slots[k].slot == wire)
			return &view.slots[k];
	return NULL;
}
/* The pointer rests on the centre of the cell's rect, then the button. */
static void press_at(float x, float y, bool quick) {
	struct container_input in = {.pointer_valid = true, .pointer_x = x, .pointer_y = y};
	step(in);
	step(in);
	in.pick = !quick;
	in.quick_move = quick;
	step(in);
	in.pick = in.quick_move = false;
	step(in);
}
static void press_cell(size_t wire, bool quick) {
	const struct container_slot* cell = cell_of(wire);
	assert(cell);
	int e = container_slot_extent(&view.menu, cell);
	press_at(cell->x + e * .5F, cell->y + e * .5F, quick);
}
static void open_view(const struct kind* k, int W, unsigned pane) {
	bool opened = container_compact_open_pane(&view, k->type, (size_t)k->storage + 36, 0, W, 240, pane);
	assert(opened);
	view.menu.sort_owner = &gstate.players[0];
	step((struct container_input) {0}); /* one frame with no pointer */
}
/* pick `wire` then put it back: two clicks, both on the wire */
static void pick_and_put(const struct kind* k, const char* how, size_t wire, int which) {
	char what[96];
	struct item_data item = snapshot_item(which, wire);
	snprintf(what, sizeof what, "%s %s: pick slot %u", k->name, how, (unsigned)wire);
	if(!expect_click(what, wire, false, &item))
		return;
	peer_transaction(true);
	wait_settled(what);
	struct item_data held = {0};
	CHECK(inventory_get_picked_item(windowc_get_latest(wc()), &held) && held.id == item.id && held.count == item.count,
		  "%s: the cursor holds %u x%u after the accepted pick", what, held.id, held.count);
}

static void run_kind(const struct kind* k) {
	gstate.players[0].current_screen = NULL;
	if(gstate.players[0].windows[WINDOW]) {
		windowc_destroy(gstate.players[0].windows[WINDOW]);
		free(gstate.players[0].windows[WINDOW]);
		gstate.players[0].windows[WINDOW] = NULL;
	}
	remote = (struct server_remote) {0};
	assert(server_remote_init(&remote));
	uint16_t port;
	struct fixture f = {.listener = make_listener(&port), .peer = INVALID_SOCKET, .kind = k};
	struct thread peer_thread;
	assert(thread_create(&peer_thread, peer_open_entry, &f, 64));
	assert(server_remote_start(&remote, "127.0.0.1", port, "Cave"));
	size_t count = (size_t)k->storage + 36;
	bool open = false;
	for(unsigned ms = 0; ms < 8000 && !open; ms++) {
		pump();
		struct item_data last;
		open = atomic_load(&f.ready) && wc() && wc()->slot_count == count
			&& inventory_get_slot(windowc_get_latest(wc()), count - 1, &last) && last.id == 1;
		thread_msleep(1);
	}
	thread_join(&peer_thread);
	assert(!atomic_load(&f.failed) && open && wc()->type == k->type);
	peer = f.peer;
	current = k;
	peer_timeout(2);
	action = 0;
	size_t main = k->storage, hot = main + 27;
	bool large = k->storage == 54;

	/* (1) every listed cell, pointer at the rect centre: 640 / 802, both panes */
	for(int W = 640; W <= 802; W += 162)
	for(unsigned pane = 0; pane < 2; pane++) {
		char how[48];
		snprintf(how, sizeof how, "%d %s pointer", W, pane == CONTAINER_COMPACT_PANE_UPPER ? "P1" : "P2");
		open_view(k, W, pane);
		for(size_t n = 0; n < k->asserted_count; n++) {
			size_t wire = k->asserted[n];
			press_cell(wire, false);
			pick_and_put(k, how, wire, 0);
			if(k->type == WINDOW_TYPE_FURNACE && wire == 2) {
				/* TAKING the output: SlotFurnace takes no item back, so the
				 * server puts the window right instead */
				peer_resync(0, "after taking the furnace output");
				continue;
			}
			press_cell(wire, false); /* put it back: the slot is empty now -> item -1 */
			char what[96];
			snprintf(what, sizeof what, "%s %s: put back on slot %u", k->name, how, (unsigned)wire);
			if(expect_click(what, wire, false, NULL)) {
				peer_transaction(true);
				wait_settled(what);
			}
		}
		if(large) {
			/* the second half: the flip itself sends nothing (the next packet
			 * on the wire is the click), the same cells send 27 and 53 */
			step((struct container_input) {.page = true});
			step((struct container_input) {0});
			CHECK(view.view == 1, "Large Chest %s: + did not show half 2", how);
			static const size_t half2[2] = {27, 53};
			for(int n = 0; n < 2; n++) {
				press_cell(half2[n], false);
				pick_and_put(k, how, half2[n], 0);
				press_cell(half2[n], false);
				if(expect_click("Large Chest half 2: put back", half2[n], false, NULL)) {
					peer_transaction(true);
					wait_settled("Large Chest half 2 put back");
				}
			}
		}

		/* (2) D-pad + A, no pointer: Up from the opening focus (hotbar cell 0)
		 * is the bag slot above it; then a placed focus on the first slot */
		open_view(k, W, pane);
		CHECK(view.slots[view.menu.selected].slot == hot, "%s opens on slot %u", k->name, (unsigned)view.slots[view.menu.selected].slot);
		step((struct container_input) {.up = true});
		step((struct container_input) {0});
		step((struct container_input) {.pick = true});
		step((struct container_input) {0});
		pick_and_put(k, "D-pad Up + A", main + 18, 0);
		step((struct container_input) {.pick = true});
		step((struct container_input) {0});
		if(expect_click("D-pad: put back", main + 18, false, NULL)) {
			peer_transaction(true);
			wait_settled("D-pad put back");
		}
		assert(container_compact_focus_slot(&view, 0));
		step((struct container_input) {.pick = true});
		step((struct container_input) {0});
		pick_and_put(k, "focus + A", 0, 0);
		step((struct container_input) {.pick = true});
		step((struct container_input) {0});
		if(expect_click("focus + A: put back", 0, false, NULL)) {
			peer_transaction(true);
			wait_settled("focus + A put back");
		}

		/* (3) a press that is not on a cell sends nothing: between the boxes, on
		 * a title, on the chest's name strip. Proof: the NEXT packet on the wire
		 * is the click after them, with the next action number. */
		struct gutil_button_bounds box[2], strip = container_compact_split20_name(&view);
		assert(container_compact_boxes(&view, box) == 2);
		press_at(box[0].x + box[0].width + 3.0F, box[0].y + 60.0F, false);
		press_at(box[1].x + 40.0F, box[1].y + 10.0F, false);
		press_at(box[0].x + 20.0F, box[0].y + 10.0F, false);
		if(strip.width)
			press_at(strip.x + 100.0F, strip.y + 15.0F, false);
		press_at(4.0F, 100.0F, true);

		/* (4) quick move (shift = 1) from storage, refused: the client's own
		 * 0x6A, then the peer's snapshot B is the window and the cursor is empty */
		press_cell(0, true);
		struct item_data first = snapshot_item(0, 0);
		if(expect_click("quick move from storage slot 0 (and nothing before it)", 0, true, &first)) {
			peer_transaction(false);
			uint8_t ack[5] = {0x6A, WINDOW, (uint8_t)(action >> 8), (uint8_t)action, 1};
			expect_bytes("the client's reply to a refused quick move", ack, sizeof ack);
			peer_resync(1, "after the refused quick move");
		}
		/* quick move from the bag: shift = 1, the next action number, item from B */
		step((struct container_input) {0});
		press_cell(main + 5, true);
		struct item_data bag = snapshot_item(1, main + 5);
		if(expect_click("quick move from the bag (the next action number after a refusal)", main + 5, true, &bag)) {
			peer_transaction(false);
			uint8_t ack[5] = {0x6A, WINDOW, (uint8_t)(action >> 8), (uint8_t)action, 1};
			expect_bytes("the client's reply to the second refusal", ack, sizeof ack);
			peer_resync(1, "after the second refusal");
		}
		/* (5) a refused ORDINARY click, then the next click */
		step((struct container_input) {0});
		press_cell(hot + 8, false);
		struct item_data last = snapshot_item(1, hot + 8);
		if(expect_click("pick the last hotbar slot", hot + 8, false, &last)) {
			peer_transaction(false);
			uint8_t ack[5] = {0x6A, WINDOW, (uint8_t)(action >> 8), (uint8_t)action, 1};
			expect_bytes("the client's reply to a refused pick", ack, sizeof ack);
			peer_resync(1, "after the refused pick");
			step((struct container_input) {0});
			press_cell(hot + 8, false);
			if(expect_click("the click after a refusal", hot + 8, false, &last)) {
				peer_transaction(true);
				wait_settled("click after a refusal");
				press_cell(hot + 8, false);
				if(expect_click("put back after a refusal", hot + 8, false, NULL)) {
					peer_transaction(true);
					wait_settled("put back after a refusal");
				}
			}
		}
		/* the next layout starts from the first snapshot again */
		peer_resync(0, "back to the first snapshot");
		step((struct container_input) {0});
	}

	/* (6) Close: Packet101 for this window */
	bool closed = false;
	for(int n = 0; n < 8 && !closed; n++)
		closed = step((struct container_input) {.close = n == 0});
	static const uint8_t close_window[] = {0x65, WINDOW};
	expect_bytes("Close", close_window, sizeof close_window);
	CHECK(closed, "%s: Close did not close the view", k->name);

	server_remote_cancel(&remote);
	closesocket(peer);
	closesocket(f.listener);
	server_remote_destroy(&remote);
	printf("  %s: %u clicks byte-exact; pointer, D-pad + A, quick move, refusal + resync in each of 640 / 802 x P1 / P2; Close\n",
		   k->name, (unsigned)action);
}

/* ---- the split creative picker's Inventory box = window 0 ----------------- */
/* The peer's window 0: the 2x2 and its result empty, the four leather pieces
 * worn (298..301: Item.java helmetLeather .. bootsLeather), stone elsewhere. */
static struct item_data creative_item(size_t slot) {
	if(slot < 5)
		return (struct item_data) {0};
	if(slot < 9)
		return (struct item_data) {.id = (uint16_t)(298 + (slot - 5)), .count = 1};
	return (struct item_data) {.id = 1, .count = (uint8_t)(1 + slot % 60)};
}
static struct item_data (*inventory_item)(size_t) = creative_item;
static bool peer_send_inventory(SOCKET to) {
	uint8_t packet[4 + 45 * 5];
	size_t off = 0;
	packet[off++] = 0x68; /* Packet104WindowItems, window 0 */
	packet[off++] = 0;
	put_i16(packet + off, 45);
	off += 2;
	for(size_t slot = 0; slot < 45; slot++) {
		struct item_data item = inventory_item(slot);
		off += put_stack(packet + off, item.id ? &item : NULL);
	}
	return socket_write_fragmented(to, packet, off);
}
static void* peer_inventory_entry(void* user) {
	struct fixture* f = user;
	f->peer = accept(f->listener, NULL, NULL);
	if(f->peer == INVALID_SOCKET) {
		atomic_store(&f->failed, true);
		return NULL;
	}
	static const uint8_t login_response[]
		= {0x01, 0,0,0,0x2A, 0,0, 0,0,0,0,0,0,0x27,0x0F, 0};
	uint8_t input[8];
	if(!peer_login(f->peer) || !socket_write_fragmented(f->peer, login_response, sizeof(login_response))
	   || !socket_read_exact(f->peer, input, 1) || input[0] != 0x00
	   || !peer_send_inventory(f->peer))
		atomic_store(&f->failed, true);
	atomic_store(&f->ready, true);
	return NULL;
}
static struct creative_picker picker;
static struct input_player_frame pad(void) {
	struct input_player_frame f = {.connected = true, .category = INPUT_CAT_NUNCHUK};
	for(int b = 0; b < IB_COUNT; b++)
		f.glyphs[b] = -1;
	return f;
}
static enum creative_picker_action cstep(struct input_player_frame f) {
	return creative_picker_update(&picker, &f, 0, 0, picker.width, picker.height, 1.0F / 60.0F,
		container_menu_send, NULL);
}
static enum creative_picker_action ctap(enum input_button b) {
	struct input_player_frame f = pad();
	f.pressed[b] = f.down[b] = true;
	enum creative_picker_action r = cstep(f);
	return r == CREATIVE_PICKER_KEEP ? cstep(pad()) : r;
}
/* the pointer rests on the centre of the box cell of `wire`, then the button */
static void cpress_cell(size_t wire, enum input_button b) {
	const struct container_slot* cell = NULL;
	for(size_t k = 0; k < picker.slot_count; k++)
		if(picker.slots[k].slot == wire)
			cell = &picker.slots[k];
	assert(cell && cell->extent == 28);
	struct input_player_frame f = pad();
	f.pointer_valid = true;
	f.pointer_x = cell->x + 14.0F;
	f.pointer_y = cell->y + 14.0F;
	cstep(f);
	cstep(f);
	f.pressed[b] = f.down[b] = true;
	cstep(f);
	f.pressed[b] = f.down[b] = false;
	cstep(f);
}
static void cpick_and_put(const char* how, size_t wire, bool pointer) {
	char what[96];
	struct item_data item = creative_item(wire);
	snprintf(what, sizeof what, "creative %s: pick slot %u", how, (unsigned)wire);
	if(!expect_click(what, wire, false, &item))
		return;
	peer_transaction(true);
	wait_settled(what);
	struct item_data held = {0};
	CHECK(inventory_get_picked_item(windowc_get_latest(wc()), &held) && held.id == item.id && held.count == item.count,
		  "%s: the cursor holds %u x%u after the accepted pick", what, held.id, held.count);
	if(pointer) cpress_cell(wire, IB_GUI_CLICK);
	else ctap(IB_GUI_CLICK);
	snprintf(what, sizeof what, "creative %s: put back on slot %u", how, (unsigned)wire);
	if(expect_click(what, wire, false, NULL)) {
		peer_transaction(true);
		wait_settled(what);
	}
}
static void run_creative(void) {
	gstate.players[0].current_screen = NULL;
	win = WINDOWC_INVENTORY;
	remote = (struct server_remote) {0};
	assert(server_remote_init(&remote));
	uint16_t port;
	struct fixture f = {.listener = make_listener(&port), .peer = INVALID_SOCKET, .kind = NULL};
	struct thread peer_thread;
	assert(thread_create(&peer_thread, peer_inventory_entry, &f, 64));
	assert(server_remote_start(&remote, "127.0.0.1", port, "Cave"));
	bool open = false;
	for(unsigned ms = 0; ms < 8000 && !open; ms++) {
		pump();
		struct item_data last;
		open = atomic_load(&f.ready) && wc() && wc()->slot_count == 45
			&& inventory_get_slot(windowc_get_latest(wc()), 44, &last) && last.id == 1;
		thread_msleep(1);
	}
	thread_join(&peer_thread);
	assert(!atomic_load(&f.failed) && open && wc()->type == WINDOW_TYPE_INVENTORY);
	peer = f.peer;
	peer_timeout(2);
	action = 0;
	/* CavEX creative is local only; the flags are set by hand so the box's
	 * cells can be driven against the socket */
	gstate.config_creative = true;
	gstate.remote_session = false;
	static const size_t asserted[] = {5, 6, 7, 8, 9, 35, 36, 44};
	/* (1) pointer at the centre of each relocated cell: 640 / 802, both halves */
	for(int W = 640; W <= 802; W += 162)
	for(unsigned pane = 0; pane < 2; pane++) {
		char how[48];
		snprintf(how, sizeof how, "%d %s pointer", W, pane == CREATIVE_PICKER_PANE_UPPER ? "P1" : "P2");
		creative_picker_open_pane(&picker, &gstate.players[0], 0, W, 240, pane);
		cstep(pad());
		CHECK(picker.slot_count == 40, "creative %s: %u slot descriptors", how, picker.slot_count);
		for(size_t n = 0; n < sizeof(asserted) / sizeof(asserted[0]); n++) {
			cpress_cell(asserted[n], IB_GUI_CLICK);
			cpick_and_put(how, asserted[n], true);
		}

		/* (2) D-pad + A, no pointer: nine Rights along the list's first row cross
		 * to the helmet (5); Down three times is the boots (8); Right is hotbar
		 * cell 0 (36); Up is the bag slot above it (27) */
		creative_picker_open_pane(&picker, &gstate.players[0], 0, W, 240, pane);
		cstep(pad());
		for(int k = 0; k < 9; k++) ctap(IB_GUI_RIGHT);
		ctap(IB_GUI_CLICK);
		cpick_and_put("D-pad (helmet)", 5, false);
		for(int k = 0; k < 3; k++) ctap(IB_GUI_DOWN);
		ctap(IB_GUI_CLICK);
		cpick_and_put("D-pad (boots)", 8, false);
		ctap(IB_GUI_RIGHT);
		ctap(IB_GUI_CLICK);
		cpick_and_put("D-pad (hotbar 0)", 36, false);
		ctap(IB_GUI_UP);
		ctap(IB_GUI_CLICK);
		cpick_and_put("D-pad (bag above hotbar 0)", 27, false);
		/* (3) Take and To inventory are CavEX-local requests with no Beta packet,
		 * and a press on the list, a title or the name strip is no slot click:
		 * the NEXT packet on the wire is the click after them, on the next
		 * action number */
		creative_picker_open_pane(&picker, &gstate.players[0], 0, W, 240, pane);
		cstep(pad());
		ctap(IB_GUI_CLICK);		 /* Take */
		ctap(IB_GUI_QUICK_MOVE); /* To inventory */
		struct creative_picker_layout L;
		creative_picker_layout_pane(W, 240, 0, pane, &L);
		for(int n = 0; n < 4; n++) {
			struct input_player_frame at = pad();
			at.pointer_valid = true;
			at.pointer_x = n == 0 ? L.grid_x + 14.0F : n == 1 ? L.title_x + 4.0F : n == 2 ? L.strip.x + 100.0F
				: L.box.x + L.box.width + 3.0F;
			at.pointer_y = n == 0 ? L.grid_y + 14.0F : n == 1 ? L.title_y + 4.0F : n == 2 ? L.strip.y + 14.0F
				: L.box.y + 40.0F;
			cstep(at);
			cstep(at);
			for(int b = 0; b < 2; b++) {
				struct input_player_frame press = at;
				enum input_button button = b ? IB_GUI_QUICK_MOVE : IB_GUI_CLICK;
				press.pressed[button] = press.down[button] = true;
				cstep(press);
				cstep(at);
			}
		}
		cstep(pad());
		cstep(pad());
		/* (4) quick move from the bag: shift = 1; the peer refuses it, the
		 * client answers with its own 0x6A and shows the server's window again */
		cpress_cell(9, IB_GUI_QUICK_MOVE);
		struct item_data first = creative_item(9);
		if(expect_click("creative: quick move from bag slot 9 (and nothing before it)", 9, true, &first)) {
			peer_transaction(false);
			uint8_t ack[5] = {0x6A, 0, (uint8_t)(action >> 8), (uint8_t)action, 1};
			expect_bytes("creative: the client's reply to a refused quick move", ack, sizeof ack);
			static const uint8_t cursor_empty[] = {0x67, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
			assert(peer_send_inventory(peer));
			assert(socket_write_fragmented(peer, cursor_empty, sizeof cursor_empty));
			bool same = false;
			for(unsigned ms = 0; ms < 5000 && !same; ms++) {
				pump();
				same = settled() && !inventory_get_picked_item(windowc_get_latest(wc()), NULL);
				for(size_t slot = 5; slot < 45 && same; slot++) {
					struct item_data got = {0}, want = creative_item(slot);
					same = inventory_get_slot(windowc_get_latest(wc()), slot, &got) && got.id == want.id
						&& got.count == want.count;
				}
				thread_msleep(1);
			}
			CHECK(same, "creative: after the server's window + cursor the client does not show them");
		}
	}

	/* (5) a remote session never has the picker: it closes, nothing is sent
	 * (the next packet is still the click below) */
	gstate.remote_session = true;
	struct input_player_frame a = pad();
	a.pressed[IB_GUI_CLICK] = a.down[IB_GUI_CLICK] = true;
	CHECK(cstep(a) == CREATIVE_PICKER_CLOSE, "creative: a remote session kept the picker open");
	gstate.remote_session = false;
	creative_picker_open_pane(&picker, &gstate.players[0], 0, 802, 240, CREATIVE_PICKER_PANE_UPPER);
	cstep(pad());
	cpress_cell(44, IB_GUI_CLICK);
	cpick_and_put("after the refusal", 44, true);
	/* (6) Close: Packet101 for window 0 */
	enum creative_picker_action closed = CREATIVE_PICKER_KEEP;
	for(int n = 0; n < 8 && closed == CREATIVE_PICKER_KEEP; n++) {
		struct input_player_frame c = pad();
		if(n == 0) c.pressed[IB_INVENTORY] = c.down[IB_INVENTORY] = true;
		closed = cstep(c);
	}
	static const uint8_t close_window[] = {0x65, 0};
	expect_bytes("creative: Close", close_window, sizeof close_window);
	CHECK(closed == CREATIVE_PICKER_CLOSE, "creative: Close did not close the picker");
	gstate.config_creative = false;
	server_remote_cancel(&remote);
	closesocket(peer);
	closesocket(f.listener);
	server_remote_destroy(&remote);
	printf("  creative Inventory box (window 0): %u clicks byte-exact; pointer, D-pad + A, silent Take / To inventory, "
		   "refusal + resync in each of 640 / 802 x P1 / P2; Close\n", (unsigned)action);
	win = WINDOW;
}

/* ---- the SURVIVAL inventory through the crafting station = window 0 --------
 * Review round 1 (Astra): the personal inventory a survival player opens is
 * the crafting station (recipe_browser), not container_compact, so its
 * relocated cells are pressed here too, through recipe_station_step,
 * container_menu_send, server_remote and mp_codec, in a REMOTE session.
 * Window 0, Beta's ContainerPlayer ids: craft result 0, the 2x2 1..4, armour
 * 5..8, bag 9..35, hotbar 36..44.
 *   split (640 / 802 x P1 / P2): armour 5 6 7 8, bag 9 35, the box's own
 *     hotbar row 36 44 (a split pane shows no 2x2);
 *   full screen (640 / 802): the craft RESULT slot 0, the 2x2's slot 1,
 *     armour 5 8, bag 9 35 (the hotbar is the live HUD row there).
 * In every one of the six layouts: the pointer at each cell's centre (pick +
 * put back), D-pad + A, quick move (shift = 1) refused, an ordinary click
 * refused, the client's own 0x6A each time, the server's window + cursor
 * afterwards, and the next click on the next action number. Taking the
 * result (slot 0): the click carries the result stack the server showed; the
 * server then puts the window right (SlotCrafting takes nothing back). */
static struct item_data survival_item(size_t slot) {
	if(slot == 0)
		return (struct item_data) {.id = 5, .count = 4}; /* the server's craft result: 4 planks */
	if(slot == 1)
		return (struct item_data) {.id = 17, .count = 1}; /* one log in the 2x2 */
	return creative_item(slot);
}
static struct recipe_browser station;
static struct container_glyphs station_glyphs;
static enum recipe_station_result sstep(struct container_input in) {
	return recipe_station_step(&station, &gstate.players[0], 0, wc(), &in, &station_glyphs, 1.0F / 60.0F,
		container_menu_send, NULL);
}
static const struct container_slot* scell(size_t wire) {
	const struct recipe_station* st = &station.station;
	for(size_t k = 0; k < st->slot_count; k++)
		if(st->slots[k].slot == wire)
			return &st->slots[k];
	return NULL;
}
static void spress_cell(size_t wire, bool quick) {
	const struct container_slot* cell = scell(wire);
	assert(cell && cell->extent);
	struct container_input in = {.pointer_valid = true, .pointer_x = cell->x + cell->extent * .5F,
		.pointer_y = cell->y + cell->extent * .5F};
	sstep(in);
	sstep(in);
	in.pick = !quick;
	in.quick_move = quick;
	sstep(in);
	in.pick = in.quick_move = false;
	sstep(in);
}
static void sopen(int W, int H, unsigned pane) {
	bool opened = recipe_station_open_pane(&station, WINDOWC_INVENTORY, wc(), 0, W, H, pane);
	assert(opened);
	for(int k = 0; k < 80; k++)
		sstep((struct container_input) {0});
	if(!station.station.slots_focus) {
		sstep((struct container_input) {.page_swap = true});
		sstep((struct container_input) {0});
	}
	CHECK(station.station.slots_focus, "station %dx%d: the highlight is not on the window's slots", W, H);
}
/* the server's window 0 + an empty cursor, until the client shows them */
static void survival_resync(const char* what) {
	static const uint8_t cursor_empty[] = {0x67, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
	assert(peer_send_inventory(peer));
	assert(socket_write_fragmented(peer, cursor_empty, sizeof cursor_empty));
	bool same = false;
	for(unsigned ms = 0; ms < 5000 && !same; ms++) {
		pump();
		same = settled() && !inventory_get_picked_item(windowc_get_latest(wc()), NULL);
		for(size_t slot = 0; slot < 45 && same; slot++) {
			struct item_data got = {0}, want = survival_item(slot);
			bool have = inventory_get_slot(windowc_get_latest(wc()), slot, &got) && got.id;
			same = want.id ? have && got.id == want.id && got.count == want.count : !have;
		}
		thread_msleep(1);
	}
	CHECK(same, "station %s: after the server's window + cursor the client does not show them", what);
}
static void sput_back(const char* how, size_t wire, bool pointer) {
	char what[112];
	if(pointer) spress_cell(wire, false);
	else {
		sstep((struct container_input) {.pick = true});
		sstep((struct container_input) {0});
	}
	snprintf(what, sizeof what, "station %s: put back on slot %u", how, (unsigned)wire);
	if(expect_click(what, wire, false, NULL)) {
		peer_transaction(true);
		wait_settled(what);
	}
}
static bool spicked(const char* how, size_t wire) {
	char what[112];
	struct item_data item = survival_item(wire);
	snprintf(what, sizeof what, "station %s: pick slot %u", how, (unsigned)wire);
	if(!expect_click(what, wire, false, &item))
		return false;
	peer_transaction(true);
	wait_settled(what);
	return true;
}
static void run_survival(void) {
	gstate.players[0].current_screen = NULL;
	win = WINDOWC_INVENTORY;
	inventory_item = survival_item;
	gstate.config_creative = false;
	remote = (struct server_remote) {0};
	assert(server_remote_init(&remote));
	uint16_t port;
	struct fixture f = {.listener = make_listener(&port), .peer = INVALID_SOCKET, .kind = NULL};
	struct thread peer_thread;
	assert(thread_create(&peer_thread, peer_inventory_entry, &f, 64));
	assert(server_remote_start(&remote, "127.0.0.1", port, "Cave"));
	bool open = false;
	for(unsigned ms = 0; ms < 8000 && !open; ms++) {
		pump();
		struct item_data last, result;
		open = atomic_load(&f.ready) && wc() && wc()->slot_count == 45
			&& inventory_get_slot(windowc_get_latest(wc()), 44, &last) && last.id == 1
			&& inventory_get_slot(windowc_get_latest(wc()), 0, &result) && result.id == 5;
		thread_msleep(1);
	}
	thread_join(&peer_thread);
	assert(!atomic_load(&f.failed) && open && wc()->type == WINDOW_TYPE_INVENTORY);
	peer = f.peer;
	peer_timeout(2);
	action = 0;
	gstate.remote_session = true; /* the real thing: a remote survival session */
	struct input_player_frame frame = pad();
	container_compact_player_glyphs(&station_glyphs, &frame);
	static const struct { int W, H; unsigned pane; const char* name; size_t cells[8]; size_t count; } layouts[] = {
		{640, 240, RECIPE_STATION_PANE_UPPER, "640 P1", {5, 6, 7, 8, 9, 35, 36, 44}, 8},
		{640, 240, RECIPE_STATION_PANE_LOWER, "640 P2", {5, 6, 7, 8, 9, 35, 36, 44}, 8},
		{802, 240, RECIPE_STATION_PANE_UPPER, "802 P1", {5, 6, 7, 8, 9, 35, 36, 44}, 8},
		{802, 240, RECIPE_STATION_PANE_LOWER, "802 P2", {5, 6, 7, 8, 9, 35, 36, 44}, 8},
		{640, 480, RECIPE_STATION_PANE_LOWER, "640 full", {0, 1, 5, 8, 9, 35}, 6},
		{802, 480, RECIPE_STATION_PANE_LOWER, "802 full", {0, 1, 5, 8, 9, 35}, 6},
	};
	for(size_t l = 0; l < sizeof(layouts) / sizeof(layouts[0]); l++) {
		char how[48];
		int W = layouts[l].W, H = layouts[l].H;
		/* (1) the pointer at the centre of each cell */
		snprintf(how, sizeof how, "%s pointer", layouts[l].name);
		sopen(W, H, layouts[l].pane);
		struct recipe_station_layout L;
		recipe_station_layout_pane(2, W, H, layouts[l].pane, &L);
		for(size_t n = 0; n < layouts[l].count; n++) {
			size_t wire = layouts[l].cells[n];
			const struct container_slot* cell = scell(wire);
			/* the cell is where the layout puts that wire slot */
			if(cell && wire >= 9 && wire < 36)
				CHECK(cell->x == L.bag_x + (int)((wire - 9) % 9) * L.bag_cell
					&& cell->y == L.bag_y + (int)((wire - 9) / 9) * L.bag_cell,
					"station %s: bag slot %u is at %d,%d", how, (unsigned)wire, cell->x, cell->y);
			if(cell && wire >= 36)
				CHECK(cell->x == L.hotbar_x + (int)(wire - 36) * L.hotbar_cell && cell->y == L.hotbar_y,
					"station %s: hotbar slot %u is at %d,%d", how, (unsigned)wire, cell->x, cell->y);
			if(cell && wire == 0)
				CHECK(cell->x == L.output_x && cell->y == L.output_y, "station %s: the result slot is at %d,%d", how,
					cell->x, cell->y);
			spress_cell(wire, false);
			if(!spicked(how, wire))
				continue;
			if(wire == 0) {
				/* TAKING the craft result: nothing goes back into slot 0 */
				survival_resync("after taking the craft result");
				continue;
			}
			struct item_data held = {0}, item = survival_item(wire);
			CHECK(inventory_get_picked_item(windowc_get_latest(wc()), &held) && held.id == item.id
				&& held.count == item.count, "station %s: the cursor holds %u x%u after picking slot %u", how, held.id,
				held.count, (unsigned)wire);
			sput_back(how, wire, true);
		}
		/* (2) D-pad + A, no pointer: one step Up from where the highlight
		 * opens; the packet names the highlighted descriptor's wire slot */
		snprintf(how, sizeof how, "%s D-pad", layouts[l].name);
		sopen(W, H, layouts[l].pane);
		size_t before = station.station.menu.selected;
		sstep((struct container_input) {.up = true});
		sstep((struct container_input) {0});
		size_t sel = station.station.menu.selected;
		size_t wire = station.station.slots[sel].slot;
		CHECK(sel != before && wire >= 9 && wire < 45, "station %s: Up moved the highlight to slot %u", how,
			(unsigned)wire);
		sstep((struct container_input) {.pick = true});
		sstep((struct container_input) {0});
		if(spicked(how, wire))
			sput_back(how, wire, false);
		/* (3) quick move (shift = 1) from the bag, refused */
		snprintf(how, sizeof how, "%s refusals", layouts[l].name);
		spress_cell(9, true);
		struct item_data first = survival_item(9);
		if(expect_click("station: quick move from bag slot 9", 9, true, &first)) {
			peer_transaction(false);
			uint8_t ack[5] = {0x6A, 0, (uint8_t)(action >> 8), (uint8_t)action, 1};
			expect_bytes("station: the client's reply to a refused quick move", ack, sizeof ack);
			survival_resync("after the refused quick move");
		}
		/* (4) an ordinary click refused, then the next click */
		sstep((struct container_input) {0});
		spress_cell(35, false);
		struct item_data last = survival_item(35);
		if(expect_click("station: pick bag slot 35", 35, false, &last)) {
			peer_transaction(false);
			uint8_t ack[5] = {0x6A, 0, (uint8_t)(action >> 8), (uint8_t)action, 1};
			expect_bytes("station: the client's reply to a refused pick", ack, sizeof ack);
			survival_resync("after the refused pick");
			sstep((struct container_input) {0});
			spress_cell(35, false);
			if(spicked(how, 35))
				sput_back(how, 35, true);
		}
	}
	/* (5) Close: Packet101 for window 0 */
	enum recipe_station_result closed = RECIPE_STATION_NONE;
	for(int n = 0; n < 8 && closed == RECIPE_STATION_NONE; n++)
		closed = sstep((struct container_input) {.close = n == 0});
	static const uint8_t close_window[] = {0x65, 0};
	expect_bytes("station: Close", close_window, sizeof close_window);
	CHECK(closed == RECIPE_STATION_CLOSED, "station: Close did not close the station");
	gstate.remote_session = false;
	inventory_item = creative_item;
	server_remote_cancel(&remote);
	closesocket(peer);
	closesocket(f.listener);
	server_remote_destroy(&remote);
	printf("  survival inventory through the crafting station (window 0): %u clicks byte-exact; split 640 / 802 x P1 / P2 "
		   "and full 640 / 802: pointer (full: the craft result slot 0), D-pad + A, quick move, refusal + resync; Close\n",
		   (unsigned)action);
	win = WINDOW;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	assert(svin_init());
	assert(clin_init());
	blocks_init();
	items_init();
	world_create(&gstate.world);
	dict_entity_init(gstate.entities);
	particle_init();
	puts("DESIGN-BUILD 11-22: split containers on the wire (0x66 / 0x6A / 0x65)");
	for(size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++)
		run_kind(&kinds[k]);
	run_creative();
	run_survival();
	if(failures) {
		printf("FAIL split container wire: %d check(s) failed\n", failures);
		return 1;
	}
	puts("PASS split container wire");
	return 0;
}
