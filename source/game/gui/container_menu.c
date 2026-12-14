/* Copyright (c) 2026 CaveWii contributors. GPL-3.0-or-later. */
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../item/inventory_click.h"
#include "../../item/items.h"
#include "../../network/server_interface.h"
#include "../../platform/input.h"
#include "../../platform/menu_sound.h"
#include "../../platform/texture.h"
#include "../../platform/input_owner.h"
#include "../../platform/input_glyph.h"
#include "../../platform/gfx.h"
#include "../game_state.h"
#include "container_menu.h"
#include "screen.h"

/* Commit-timed transfer cues (docs/ui_design/approved/specs/sound-events.md:
 * "Item cue once after a successful pickup, placement, split-one or quick
 * move; no second confirmation for the same transfer", "Empty slots, blocked
 * moves ... are silent", "Keep the approved crafting cues and recipes
 * unchanged", and the runtime rule "Actual transfer/save success hooks must
 * come from authoritative completed operations").
 *
 * windowc_action_apply_result promotes an ACCEPTED action's own snapshot to
 * the head of the revision list and frees its predecessors, so the head node's
 * action id IS the last authoritatively committed action -- and, because the
 * predecessors are freed with it, a HIGH-WATER MARK: everything issued at or
 * before that id has committed. The non-commit outcomes are distinguishable
 * without a second source of truth: a rejection bumps wc->rejection_serial
 * (and leaves the head where it was), while a handoff/correction discard, a
 * server-authoritative slot write and a window re-create all bump
 * wc->generation (window_container.c windowc_create/_slot_change/
 * _discard_pending_actions). An arm therefore records BOTH, and only an
 * unchanged serial AND an unchanged generation AND a head id that has reached
 * the armed action is a commit.
 *
 * Arms live in a small FIFO ring rather than a single slot: ordinary clicks
 * are not gated on the previous reply (only quick moves are, via
 * wc->quick_pending), so two rapid clicks used to overwrite one arm and lose
 * the first accept's cue entirely. Ring entries are armed in issue order and
 * the server replies in that same order, so resolution is a plain FIFO drain.
 */
static void container_menu_cue_pop(struct container_menu* menu) {
	menu->item_cue_head
		= (uint8_t)((menu->item_cue_head + 1) % CONTAINER_MENU_CUE_PENDING);
	menu->item_cue_count--;
}

static void container_menu_cue_arm(struct container_menu* menu,
								   const struct window_container* wc,
								   uint16_t action, enum menu_sound_event cue) {
	if(menu->item_cue_count >= CONTAINER_MENU_CUE_PENDING) {
		/* Deeper pipelining than a player can produce inside the dispatcher's
		 * own 90 ms item guard. Retire the oldest arm and COUNT it -- the cue
		 * is dropped on the record, never silently. */
		if(menu->item_cue_dropped != UINT16_MAX) menu->item_cue_dropped++;
		container_menu_cue_pop(menu);
	}
	size_t at = (menu->item_cue_head + menu->item_cue_count)
		% CONTAINER_MENU_CUE_PENDING;
	menu->item_cue[at] = (struct container_menu_cue) {
		.serial = wc->rejection_serial, .generation = wc->generation,
		.action = action, .cue = (uint8_t)cue,
	};
	menu->item_cue_count++;
}

static void container_menu_item_cue(struct container_menu* menu,
									struct window_container* wc) {
	if(!menu->item_cue_count)
		return;
	if(!wc) {
		menu->item_cue_count = 0;
		return;
	}
	/* critique-1028 r2: the ACCEPTANCE watermark, not the list head -- the
	 * reply deadline (windowc_commit_pending) advances the head without any
	 * server confirmation, and a cue must follow only a real accept. */
	uint16_t head = wc->accepted_action;
	while(menu->item_cue_count) {
		const struct container_menu_cue* entry = &menu->item_cue[menu->item_cue_head];
		if(entry->serial != wc->rejection_serial
		   || entry->generation != wc->generation) {
			/* Rejected transfer, or the window was reset/corrected between the
			 * click and its reply: silent, and the arm is RETIRED here so a
			 * later unrelated accept -- including one whose ids restart from
			 * zero after a windowc_create -- can never fire it. */
			container_menu_cue_pop(menu);
			continue;
		}
		/* Unsigned 16-bit distance: "the head has not reached this action yet"
		 * is the far half of the id space. */
		if((uint16_t)(head - entry->action) >= 0x8000u)
			return; /* still predicted only -- no cue on a submitted transfer */
		enum menu_sound_event cue = (enum menu_sound_event)entry->cue;
		container_menu_cue_pop(menu);
		audio_menu_event(cue, time_get());
	}
}

size_t container_menu_neighbor(const struct container_slot* slots, size_t count,
							   size_t selected, int direction) {
	if(!slots || selected >= count)
		return 0;
	size_t result = selected;
	int best = INT_MAX;
	for(size_t k = 0; k < count; k++) {
		int dx = slots[k].x - slots[selected].x;
		int dy = slots[k].y - slots[selected].y;
		bool horizontal = direction == -2 || direction == 2;
		bool eligible = direction == -2 ? dx < 0 : direction == 2 ? dx > 0
			: direction == -1 ? dy < 0 : direction == 1 && dy > 0;
		int distance = horizontal ? dx * dx + dy * dy * 8
			: dx * dx * 8 + dy * dy;
		if(eligible && distance < best) {
			best = distance;
			result = k;
		}
	}
	return result;
}

/* ---- UI card 02: the live hotbar row (container_menu.h) ------------------ */
struct gutil_button_bounds container_live_hotbar_cell(int width, int height,
	int k) {
	const int s = GFX_GUI_SCALE;
	/* screen_ingame.c's own anchors: bar left (width - 182 s) / 2, bar top
	 * screen_ingame_hotbar_top; the selector frame is 1 unit outside the bar
	 * and 24 units wide, so the cell is 1 unit inside it, 20 units square. */
	return (struct gutil_button_bounds) {(width - 182 * s) / 2 + s + 20 * s * k,
		screen_ingame_hotbar_top(height, s) + s, 20 * s, 20 * s};
}

void container_live_hotbar_slots(struct container_slot out[9], int width,
	int height, size_t hotbar_base) {
	for(int k = 0; k < 9; k++) {
		struct gutil_button_bounds cell = container_live_hotbar_cell(width,
			height, k);
		out[k] = (struct container_slot) {cell.x, cell.y,
			hotbar_base + (size_t)k, (uint8_t)cell.width};
	}
}

int container_menu_live_index(const struct container_menu* menu, size_t index) {
	if(!menu || !menu->live_count || index < menu->live_first
	   || index >= menu->live_first + menu->live_count)
		return -1;
	return (int)(index - menu->live_first);
}

/* container_menu_neighbor over the BOX cells only (live cells skipped), with
 * Left/Right kept on the row: a cell counts only if its rows overlap the
 * selected cell's, so a side edge never jumps diagonally into another box. */
static size_t live_box_neighbor(const struct container_menu* menu,
	const struct container_slot* slots, size_t count, size_t selected,
	int direction) {
	size_t result = selected;
	int best = INT_MAX;
	int extent = container_slot_extent(menu, &slots[selected]);
	bool horizontal = direction == -2 || direction == 2;
	for(size_t k = 0; k < count; k++) {
		if(k == selected || container_menu_live_index(menu, k) >= 0)
			continue;
		int dx = slots[k].x - slots[selected].x;
		int dy = slots[k].y - slots[selected].y;
		bool eligible = direction == -2 ? dx < 0 : direction == 2 ? dx > 0
			: direction == -1 ? dy < 0 : direction == 1 && dy > 0;
		if(horizontal && (dy >= extent
		   || dy <= -container_slot_extent(menu, &slots[k])))
			eligible = false;
		if(!horizontal && menu->live_in_box && (dx >= extent
		   || dx <= -container_slot_extent(menu, &slots[k])))
			eligible = false; /* r20 split: Up/Down stay in the column */
		int distance = horizontal ? dx * dx + dy * dy * 8
			: dx * dx * 8 + dy * dy;
		if(eligible && distance < best) {
			best = distance;
			result = k;
		}
	}
	return result;
}

/* The box row `at` sits in: the box cells on its y that touch it, left to
 * right (a gap wider than half a cell ends the box). Returns the length and
 * `at`'s column number in *column. */
#define LIVE_ROW_MAX 16
static size_t live_box_row(const struct container_menu* menu,
	const struct container_slot* slots, size_t count, size_t at,
	size_t row[LIVE_ROW_MAX], size_t* column) {
	size_t n = 0;
	row[n++] = at;
	*column = 0;
	for(int side = -1; side <= 1; side += 2) {
		size_t edge = at;
		for(;;) {
			size_t next = count;
			int reach = container_slot_extent(menu, &slots[edge]) * 3 / 2;
			for(size_t k = 0; k < count; k++) {
				if(container_menu_live_index(menu, k) >= 0
				   || slots[k].y != slots[at].y)
					continue;
				int dx = (slots[k].x - slots[edge].x) * side;
				if(dx > 0 && dx <= reach && (next == count
				   || (slots[k].x - slots[next].x) * side < 0))
					next = k;
			}
			if(next == count || n >= LIVE_ROW_MAX)
				break;
			if(side < 0) {
				memmove(row + 1, row, n * sizeof(row[0]));
				row[0] = next;
				(*column)++;
			} else row[n] = next;
			n++;
			edge = next;
		}
	}
	return n;
}

size_t container_menu_live_step(struct container_menu* menu,
	const struct container_slot* slots, size_t count, size_t selected,
	int direction) {
	if(!menu || !slots || selected >= count)
		return 0;
	size_t row[LIVE_ROW_MAX], column;
	int live = container_menu_live_index(menu, selected);
	if(live >= 0) {
		if(direction == -2)
			return live > 0 ? selected - 1 : selected;
		if(direction == 2)
			return live + 1 < menu->live_count ? selected + 1 : selected;
		if(direction != -1)
			return selected;
		size_t from = menu->live_return ? menu->live_return - 1 : count;
		if(from >= count || container_menu_live_index(menu, from) >= 0) {
			/* Not walked down to (opening focus, pointer): the bag slot
			 * straight above in Beta's slot order -- in every window the
			 * hotbar is the 9 slots after the last main row, 9 to a row
			 * (the wire ids container_live_hotbar_slots documents). */
			for(size_t k = 0; k < count; k++)
				if(slots[selected].slot >= 9
				   && slots[k].slot == slots[selected].slot - 9
				   && container_menu_live_index(menu, k) < 0)
					return k;
			from = live_box_neighbor(menu, slots, count, selected, -1);
		}
		if(from == selected)
			return selected; /* no box above */
		size_t n = live_box_row(menu, slots, count, from, row, &column);
		return row[(size_t)live < n ? (size_t)live : n - 1];
	}
	size_t next = live_box_neighbor(menu, slots, count, selected, direction);
	if(next != selected || direction != 1)
		return next;
	/* the bottom row of a box: down onto the live hotbar, same column */
	live_box_row(menu, slots, count, selected, row, &column);
	menu->live_return = selected + 1;
	return menu->live_first
		+ (column < menu->live_count ? column : (size_t)menu->live_count - 1);
}

/* READ-ONLY. See container_menu.h for the contract and every -1 case. Touches
 * nothing: no field of *menu, no static, no audio cue. */
int container_menu_focus_player_slot(const struct container_menu* menu,
									 const struct container_slot* slots,
									 size_t count) {
	size_t slot;
	if(!menu || !slots || menu->selected >= count)
		return -1;
	/* A pointer that OWNS focus has already overwritten `selected` with
	 * whatever it is hovering (container_menu_focus_step), so the answer would
	 * not be the directional one. */
	if(menu->focus.pointer_owner)
		return -1;
	/* Nothing is navigable in these three states, so a focus read would be a
	 * claim about a menu that is not listening. */
	if(menu->suspended || menu->sort_open || menu->close_requested)
		return -1;
	slot = slots[menu->selected].slot;
	if(slot < (size_t)INVENTORY_SLOT_MAIN || slot >= (size_t)INVENTORY_SIZE)
		return -1; /* output / crafting / armor, or past the window */
	return (int)slot;
}

MENU_ONE_COPY static void container_menu_read_page(struct container_input* input, unsigned player,
	const struct input_player_frame* frame) {
	if(input->close || input->suspended) { input_menu_page_cancel(player); return; }
	struct input_menu_page page;
	input_menu_page_read(player, frame, &page);
	input->page_pressed = page.pressed;
	input->page_held = page.held;
	input->page_released = page.released;
	input->page_held_ms = page.held_ms;
	input->page_swap = page.page_swap;
	input->page_hold = page.hold;
}

void container_menu_read_input(struct container_input* input,
	int x, int y, int width, int height) {
	const struct input_player_frame* owner = input_player_frame(0);
	if(owner) {
		container_menu_read_player_owned(input, 0, owner, x, y, width, height);
		return;
	}
	*input = (struct container_input) {
		.up = input_held(IB_GUI_UP) || input_pressed(IB_GUI_UP),
		.down = input_held(IB_GUI_DOWN) || input_pressed(IB_GUI_DOWN),
		.left = input_held(IB_GUI_LEFT) || input_pressed(IB_GUI_LEFT),
		.right = input_held(IB_GUI_RIGHT) || input_pressed(IB_GUI_RIGHT),
		/* HOME-CLOSE-MENU: HOME is this port's Esc, and Beta's Esc in a
		 * container is the Inventory key's close (GuiContainer.java:156-160:
		 * keyTyped closes the player's screen). */
		.close = input_pressed(IB_INVENTORY) || input_pressed(IB_HOME),
		.pick = input_pressed(IB_GUI_CLICK),
		.split = input_pressed(IB_GUI_SPLIT) || input_pressed(IB_GUI_CLICK_ALT),
		.drop = input_pressed(IB_GUI_DROP),
		.page = input_pressed(IB_GUI_PAGE),
		.previous = input_pressed(IB_GUI_PREVIOUS),
		.quick_move = input_pressed(IB_GUI_QUICK_MOVE),
	};
	struct input_player_frame page_frame = {.connected = true,
		.category = INPUT_CAT_NONE};
	page_frame.down[IB_GUI_PAGE_SWAP] = input_held(IB_GUI_PAGE_SWAP);
	page_frame.pressed[IB_GUI_PAGE_SWAP] = input_pressed(IB_GUI_PAGE_SWAP);
	page_frame.released[IB_GUI_PAGE_SWAP] = input_released(IB_GUI_PAGE_SWAP);
	container_menu_read_page(input, 0, &page_frame);
	input->pointer_valid = input_pointer(&input->pointer_x,
		&input->pointer_y, &input->pointer_angle);
	input->pointer_x -= x;
	input->pointer_y -= y;
	input->pointer_valid = input->pointer_valid && input->pointer_x >= 0
		&& input->pointer_x < width && input->pointer_y >= 0
		&& input->pointer_y < height;
}

void container_menu_read_player(struct container_input* input,
	const struct input_player_frame* frame, int x, int y, int width, int height) {
	unsigned player = frame && frame == input_player_frame(1) ? 1 : 0;
	container_menu_read_player_owned(input, player, frame, x, y, width, height);
}

MENU_ONE_COPY void container_menu_read_player_owned(struct container_input* input, unsigned player,
	const struct input_player_frame* frame, int x, int y, int width, int height) {
	*input = (struct container_input){0};
	if(!frame || !frame->connected) {
		input->suspended = true;
		input_menu_page_cancel(player);
		return;
	}
	*input = (struct container_input) {
		.up = frame->down[IB_GUI_UP], .down = frame->down[IB_GUI_DOWN],
		.left = frame->down[IB_GUI_LEFT], .right = frame->down[IB_GUI_RIGHT],
		/* HOME-CLOSE-MENU (maintainer 2026-11-28, option A): HOME is the
		 * Close role too, full screen and in a split pane, for the owner
		 * whose frame this is. Beta: Esc in a container closes it like the
		 * Inventory key (GuiContainer.java:156-160: keyTyped closes the
		 * player's screen) and never opens the Game menu
		 * (Minecraft.java:761-765, displayInGameMenu needs currentScreen ==
		 * null). The next HOME, menu gone, opens the Game menu. */
		.close = frame->pressed[IB_INVENTORY] || frame->pressed[IB_HOME],
		.pick = frame->pressed[IB_GUI_CLICK],
		.split = frame->pressed[IB_GUI_SPLIT] || frame->pressed[IB_GUI_CLICK_ALT],
		.drop = frame->pressed[IB_GUI_DROP],
		.page = frame->pressed[IB_GUI_PAGE],
		.previous = frame->pressed[IB_GUI_PREVIOUS],
		.quick_move = frame->pressed[IB_GUI_QUICK_MOVE],
	};
	container_menu_read_page(input, player, frame);
	input->pointer_valid = input_owner_pointer(frame, x, y, width, height,
		&input->pointer_x, &input->pointer_y, &input->pointer_angle);
}

bool container_menu_send(void* user, struct server_rpc* rpc) {
	(void)user;
	return svin_rpc_send(rpc);
}

void container_menu_update(struct container_menu* menu,
	const struct container_slot* slots, size_t count, int x, int y,
	uint8_t window, float dt) {
	struct container_input input;
	container_menu_read_input(&input, 0, 0, gfx_width(), gfx_height());
	struct window_container* wc = gstate.players[0].windows[window];
	menu->sort_owner = &gstate.players[0];
	container_menu_sort_layout(menu, gfx_width(), gfx_height(), wc);
	/* The bottom hint row is a pointer target too (WIRING-PLAN Q2). */
	if(wc && !menu->sort_open) {
		struct input_player_frame frame;
		input_prompt_frame(0, &frame);
		enum container_row_kind kind = container_row_kind_for(wc);
		container_row_click(kind, inventory_get_picked_item(windowc_get_latest(wc), NULL),
			kind == CONTAINER_ROW_STORAGE, &frame, 0, 0, gfx_width(), gfx_height(), &input);
	}
	/* Q7: only a PAGED chest draws header arrows, so only it hit-tests them.
	 * The unpaged full-screen chest used to test the same (invisible) rects
	 * and a click near the title jumped the focus section. */
	bool paged = menu->page_count > 1;
	if(wc && wc->type == WINDOW_TYPE_CHEST && paged && !menu->sort_open
	   && input.pick && input.pointer_valid
	   && (menu->focus.pointer_owner || !menu->focus.initialized)
	   && !input.up && !input.down && !input.left && !input.right) {
		struct gutil_button_bounds r[4];
		container_chest_header_rects(menu->sort_x, menu->sort_y, 348,
			container_chest_title(menu, wc), r);
		input.previous |= gutil_button_hit(&r[0], input.pointer_x, input.pointer_y);
		input.page |= gutil_button_hit(&r[2], input.pointer_x, input.pointer_y);
	}
	if(wc && !menu->sort_open && (input.page || input.previous)) windowc_sort_interrupt(wc);
	if(paged && wc && !menu->sort_open && !input.suspended && !menu->close_requested
	   && !input.close && input.page != input.previous) {
		/* Section L/R swaps the shown half (the split chest's page rule:
		 * "Switching views never also clicks, drops or transfers"). The focus
		 * keeps its cell; the screen refills the slot ids for the new half. */
		menu->sort_focus = false;
		menu->page = (menu->page + (input.previous ? menu->page_count - 1 : 1))
			% menu->page_count;
		audio_menu_event(MENU_SOUND_SECTION, time_get());
		menu->focus = (struct gutil_menu_focus) {.initialized = true};
		menu->repeat = (struct gutil_menu_repeat) {0};
		menu->pointer_on_slot = false;
		return;
	}
	if(!paged && wc && wc->slot_count >= 36 && !input.suspended && !menu->close_requested
	   && container_menu_section_step(menu, slots, count, wc->slot_count - 36, &input))
		return;
	if(container_menu_step(menu, slots, count, x, y, gstate.players[0].windows[window],
		window, &input, dt, container_menu_send, NULL))
		screen_set(&screen_ingame);
}

static unsigned slot_section(size_t slot, size_t main_base) {
	return slot < main_base ? 0 : slot < main_base + 27 ? 1 : 2;
}

bool container_menu_section_step(struct container_menu* menu,
	const struct container_slot* slots, size_t count, size_t main_base,
	const struct container_input* input) {
	if(menu->sort_open || input->close || (!input->page && !input->previous) || !count) return false;
	bool was_sort = menu->sort_focus;
	menu->sort_focus = false;
	if(menu->selected >= count) menu->selected = 0;
	size_t before = menu->selected;
	unsigned current = slot_section(slots[menu->selected].slot, main_base);
	menu->section_selection[current] = menu->selected;
	if(input->page != input->previous) {
		unsigned target = (current + (input->previous ? 2 : 1)) % 3;
		size_t remembered = menu->section_selection[target];
		if(remembered < count && slot_section(slots[remembered].slot, main_base) == target)
			menu->selected = remembered;
		else for(size_t k = 0; k < count; k++) {
			if(slot_section(slots[k].slot, main_base) == target) {
				menu->selected = k; break;
			}
		}
	}
	if(before != menu->selected || was_sort) audio_menu_event(MENU_SOUND_SECTION, time_get());
	menu->focus = (struct gutil_menu_focus){.initialized = true};
	menu->repeat = (struct gutil_menu_repeat){0};
	menu->pointer_on_slot = false;
	return true;
}

MENU_ONE_COPY static bool container_menu_window_blocked(const struct window_container* wc) {
	return windowc_actions_pending(wc) || wc->quick_pending
		|| wc->correction_pending || wc->transaction_reply_pending;
}

/* Close the window. Local authority (singleplayer/split): the plain request,
 * exactly as before -- callers only reach it once nothing is outstanding.
 *
 * Remote (a real Beta server): Beta's close, one Packet101 on the press, never
 * waiting for outstanding transactions. [EntityClientPlayerMP.java:132-135
 * closeScreen(): "this.sendQueue.addToSendQueue(new Packet101CloseWindow(..."
 * then "this.inventory.setItemStack((ItemStack)null);"]. A Packet106 ack still
 * owed for a rejection goes FIRST, the order Beta's client produces
 * (NetClientHandler acks a rejection the moment it arrives): the server
 * re-enables clicks only on that ack (NetServerHandler.java:523-526) and its
 * canCraft gate outlives the close (Container.java:198-209), so dropping it
 * would wedge every later click (NetServerHandler.java:499 ignores them). If
 * the ack cannot be queued the close is not sent either (honest failure).
 * After the close the window is left as Beta's client leaves it: its clicks
 * were applied locally with no rollback on silence (PlayerControllerMP.java:
 * 171-175), so outstanding predictions are COMMITTED (an accepted click gets
 * no slot/cursor update, NetServerHandler.java:502-506, so discarding would
 * strand a moved stack), and the cursor is cleared because the server's close
 * drops it without any cursor packet (server Container.java:185-190). A late
 * rejection still resyncs through Packet104 + Packet103(-1,-1). */
static bool container_menu_send_close(struct container_menu* menu,
	struct window_container* wc, uint8_t window, container_send_fn send, void* user,
	bool remote) {
	menu->close_requested = false;
	menu->close_force = false;
	if(remote && wc->transaction_reply_pending) {
		if(!send(user, &(struct server_rpc){.type = SRPC_WINDOW_TRANSACTION,
			.payload.window_transaction = {.window = window,
				.action_id = wc->transaction_reply_action, .accepted = true}})) {
			menu->send_failed = true;
			return false;
		}
		wc->transaction_reply_pending = false;
	}
	bool sent = send(user, &(struct server_rpc){.type = SRPC_WINDOW_CLOSE,
		.payload.window_close.window = window});
	menu->send_failed = !sent;
	if(sent && remote) {
		windowc_commit_pending(wc);
		inventory_clear_picked_item(windowc_get_latest(wc));
	}
	if(sent) audio_menu_event(MENU_SOUND_BACK, time_get());
	/* CONTAINER-REOPEN: the owner whose window this is no longer shows it
	 * (client_session_window_close_sent). Matched by window identity, so the
	 * full screen, the split pane and the recipe station all drop it here,
	 * not only the callers that reset it themselves; a stale id left behind
	 * reopened the closed container in player 1's pane on the next join. */
	if(sent)
		for(unsigned p = 0; p < CLIENT_LOCAL_PLAYERS; p++)
			client_session_window_close_sent(&gstate.players[p], window, wc);
	return sent;
}

/* Return only into the player's ordinary 36 slots, using ordinary acknowledged
 * clicks. Preflight all room before the first click; never swap with
 * unrelated items. Local authority keeps the acknowledged close unchanged: no
 * close packet while a cursor item or prediction remains (review M1). Against
 * a real Beta server a window close (not return_only) never waits: if the
 * window was blocked when Close was pressed, or a rejection lands during the
 * return, it closes at once the Beta way (container_menu_send_close). */
static bool container_menu_close_step(struct container_menu* menu,
	struct window_container* wc, uint8_t window, container_send_fn send, void* user) {
	bool remote = gstate.remote_session;
	bool rejected = wc->rejection_serial != menu->close_rejection_serial;
	if(remote && !menu->return_only && (wc->type == WINDOW_TYPE_INVENTORY
	   || menu->close_force || rejected))
		return container_menu_send_close(menu, wc, window, send, user, true);
	if(rejected) {
		menu->close_requested = false; menu->send_failed = true; return false;
	}
	/* Remote: only this close's OWN return click can be in flight here (a
	 * window blocked at the press took close_force above), and the predicted
	 * cursor must not be read before its ACK. */
	if(container_menu_window_blocked(wc)) return false;
	struct inventory* inv = windowc_get_latest(wc);
	struct item_data held;
	/* T12 fix r1: the PLAYER inventory closes exactly as Beta, from either
	 * page: one close-window request, never held back by a cursor stack or
	 * full storage. The window owner then drops the cursor stack
	 * (Container.java:154-160 onCraftGuiClosed) and every 2x2 craftMatrix
	 * stack (ContainerPlayer.java:48-57) -- server_local's
	 * inventory_player.c inv_on_close; a real Beta server does the same on
	 * Packet101. return_only (a sub-view returning to its parent, not a
	 * window close) keeps the acknowledged return below. */
	bool beta_close = wc->type == WINDOW_TYPE_INVENTORY && !menu->return_only;
	if(beta_close || !inventory_get_picked_item(inv, &held)) {
		if(menu->return_only) {
			menu->close_requested = false;
			return true;
		}
		return container_menu_send_close(menu, wc, window, send, user, remote);
	}
	struct item* def = item_get(&held);
	unsigned room = 0;
	size_t target = wc->slot_count;
	if(def && wc->slot_count >= 36) {
		for(int pass = 0; pass < 2; pass++) {
			for(size_t k = wc->slot_count - 36; k < wc->slot_count; k++) {
				struct item_data it = inv->items[k];
				unsigned available = 0;
				if(!pass && it.id == held.id && it.durability == held.durability
				   && it.count < def->max_stack) available = def->max_stack - it.count;
				if(pass && !it.id) available = def->max_stack;
				if(available && target == wc->slot_count) target = k;
				room += available;
			}
		}
	}
	if(room < held.count || target == wc->slot_count || menu->return_steps >= 36) {
		menu->close_requested = false; menu->return_blocked = true; return false;
	}
	uint16_t action;
	struct item_data expected = inv->items[target];
	if(!windowc_new_action(wc, &action, false, target)) {
		menu->close_requested = false; menu->send_failed = true; return false;
	}
	menu->return_steps++;
	if(!send(user, &(struct server_rpc){.type = SRPC_WINDOW_CLICK,
		.payload.window_click = {.window = window, .slot = target,
			.action_id = action, .expected = expected}})) {
		windowc_cancel_unsent(wc, action);
		menu->close_requested = false; menu->send_failed = true;
	} else windowc_get_latest(wc)->revision.sent = true;
	return false;
}

/* The slot descriptor under the pointer, or -1. One loop for the highlight
 * (container_menu_focus_step) and the pointer rule (container_menu_step). */
MENU_ONE_COPY static int container_menu_slot_at(const struct container_menu* menu,
	const struct container_slot* slots, size_t count, int x, int y,
	float px, float py) {
	for(size_t k = 0; k < count; k++) {
		int extent = container_slot_extent(menu, &slots[k]);
		if(px >= x + slots[k].x && px < x + slots[k].x + extent
		   && py >= y + slots[k].y && py < y + slots[k].y + extent)
			return (int)k;
	}
	return -1;
}

void container_menu_focus_step(struct container_menu* menu,
	const struct container_slot* slots, size_t count, int x, int y,
	const struct container_input* input, float dt) {
	menu->pointer_available = input->pointer_valid;
	menu->pointer_x = input->pointer_x;
	menu->pointer_y = input->pointer_y;
	menu->pointer_angle = input->pointer_angle;
	bool up = input->up;
	bool down = input->down;
	bool left = input->left;
	bool right = input->right;
	bool pointer_owner = gutil_menu_pointer_focus(&menu->focus,
		menu->pointer_available, menu->pointer_x, menu->pointer_y,
		up || down || left || right);
	int direction = (up || down) ? down - up : 2 * (right - left);
	int step = gutil_menu_repeat_step(&menu->repeat, direction, dt);
	int hit = -1;
	if(menu->pointer_available)
		hit = container_menu_slot_at(menu, slots, count, x, y,
			menu->pointer_x, menu->pointer_y);
	menu->pointer_hit = hit;
	menu->pointer_on_slot = pointer_owner && hit >= 0;
	if(pointer_owner)
		menu->selection_origin = GUTIL_MENU_ORIGIN_POINTER;
	if(menu->pointer_on_slot) {
		menu->selected = (size_t)hit;
		/* Round 2 (P2-2): the pointer chose this cell, so there is no box
		 * row the D-pad "came from" any more. */
		menu->live_return = 0;
	}
	if(up || down || left || right)
		menu->selection_origin = GUTIL_MENU_ORIGIN_DIRECTIONAL;
	if(step)
		menu->selected = menu->live_count
			? container_menu_live_step(menu, slots, count, menu->selected, step)
			: container_menu_neighbor(slots, count, menu->selected, step);

}

struct sort_popup_layout {
	bool locked;
	int x, y, w, h;
	int font, glyph_size;
	int title_x, title_y;
	unsigned first;
	int row_y, row_h;
	int hint_y;
	struct gutil_button_bounds apply, back;
};

static bool container_menu_sort_is_minecart(const struct container_menu* menu,
	const struct window_container* wc, int window);
static void sort_popup_layout(const struct container_menu* menu,
	const struct window_container* wc, int ox, int oy, int width, int height,
	const struct input_player_frame* frame, struct sort_popup_layout* L);

static bool container_menu_step_inner(struct container_menu* menu,
	const struct container_slot* slots, size_t count, int x, int y,
	struct window_container* wc, uint8_t window,
	const struct container_input* input, float dt,
	container_send_fn send, void* user) {
	if(!wc || !count)
		return false;
	bool sorting = wc->sort.status == WINDOW_SORT_RUNNING || wc->sort.status == WINDOW_SORT_ADMISSION;
	bool pointer_moved = input->pointer_valid && (!menu->pointer_available
		|| input->pointer_x != menu->pointer_x || input->pointer_y != menu->pointer_y);
	bool activity = input->suspended || input->close || input->pick || input->split
		|| input->drop || input->quick_move || input->page || input->previous
		|| input->up || input->down || input->left || input->right || pointer_moved;
	if(sorting && activity) windowc_sort_interrupt(wc);
	if(!sorting && activity && wc->sort.status == WINDOW_SORT_INTERRUPTED
	   && !windowc_actions_pending(wc)) wc->sort.status = WINDOW_SORT_IDLE;
	if(menu->sort_owner && !activity)
		client_session_sort_tick(menu->sort_owner, window, time_get(), send, user);
	if(menu->selected >= count)
		menu->selected = 0;
	menu->suspended = input->suspended;
	if(input->suspended) {
		menu->repeat = (struct gutil_menu_repeat){0};
		menu->sort_settle = (struct gutil_settle){0};
		menu->close_requested = false;
		menu->pointer_available = menu->pointer_on_slot = false;
		menu->pointer_hit = GUTIL_MENU_TARGET_NONE;
		return false;
	}
	if(input->close && menu->sort_open) {
		menu->sort_open = false;
		menu->sort_focus = true;
		menu->repeat = (struct gutil_menu_repeat){0};
		menu->sort_settle = (struct gutil_settle){0};
		menu->settle_valid = false;
		menu->settle_control_valid = false;
		audio_menu_event(MENU_SOUND_BACK, time_get());
		return false;
	}
	if(input->close && !menu->close_requested) {
		menu->send_failed = menu->return_blocked = menu->server_wait = false;
		menu->close_requested = true;
		menu->close_force = container_menu_window_blocked(wc);
		menu->return_steps = 0;
		menu->close_rejection_serial = wc->rejection_serial;
	}
	if(menu->close_requested)
		return container_menu_close_step(menu, wc, window, send, user);
	bool sort_supported = container_menu_sort_enabled(menu, wc)
		&& !container_menu_sort_is_minecart(menu, wc, (int)window);
	bool pointer_owner = sort_supported && gutil_menu_pointer_focus(&menu->focus,
		input->pointer_valid, input->pointer_x, input->pointer_y,
		input->up || input->down || input->left || input->right);
	struct gutil_button_bounds entry;
	container_menu_sort_entry_bounds(menu, wc, 0, 0, &entry);
	bool entry_hit = pointer_owner && gutil_button_hit(&entry, input->pointer_x, input->pointer_y);
	if(menu->sort_open && sort_supported) {
		struct input_player_frame prompt_frame;
		unsigned sort_player = menu->sort_owner == &gstate.players[1] ? 1u : 0u;
		input_prompt_frame(sort_player, &prompt_frame);
		struct sort_popup_layout L;
		sort_popup_layout(menu, wc, 0, 0, 0, 0, &prompt_frame, &L);
		if(menu->sort_operation < L.first) menu->sort_operation = L.first;
		if(menu->sort_operation > 3u) menu->sort_operation = 3u;
		bool ptr_edge = input->pointer_valid != menu->settle_valid;
		bool ptr_lost = !input->pointer_valid && menu->settle_valid;
		bool raw_row_hit = input->pointer_valid && input->pointer_x >= L.x + 12
			&& input->pointer_x < L.x + L.w - 12 && input->pointer_y >= L.row_y
			&& input->pointer_y < L.row_y + (int)(4u - L.first) * L.row_h;
		int hit = -1;
		if(pointer_owner && raw_row_hit)
			hit = (int)L.first + (int)(input->pointer_y - L.row_y) / L.row_h;
		if(hit >= 0) menu->sort_operation = (unsigned)hit;
		int step = ptr_lost ? 0
			: gutil_menu_repeat_step(&menu->repeat, input->down - input->up, dt);
		if(step > 0 && menu->sort_operation < 3u) menu->sort_operation++;
		if(step < 0 && menu->sort_operation > L.first) menu->sort_operation--;
		menu->pointer_available = input->pointer_valid;
		menu->pointer_x = input->pointer_x; menu->pointer_y = input->pointer_y;
		menu->pointer_angle = input->pointer_angle;
		/* Pointer chooses a row; Apply (or controller A) invokes the existing
		 * request. Frozen chest.html:153 does not apply on a choice click. */
		bool dir = input->up || input->down || input->left || input->right;
		bool apply = false, back = false;
		if(menu->live_count) {
			int hovered = GUTIL_SETTLE_NONE;
			if(input->pointer_valid) {
				if(gutil_button_hit(&L.apply, input->pointer_x, input->pointer_y))
					hovered = 4;
				else if(gutil_button_hit(&L.back, input->pointer_x, input->pointer_y))
					hovered = 5;
			}
			/* Always honor settled-pointer rules whenever the pointer hovers
			 * Apply/Back or a choice row (chest.html:153), and block both
			 * arrival and loss edge frames. Allow D-pad A -> Apply only when
			 * D-pad owns focus and the pointer is off all modal targets. */
			bool dpad_apply_ok = !pointer_owner && hovered == GUTIL_SETTLE_NONE
				&& !raw_row_hit && !ptr_edge;
			int focused = dpad_apply_ok ? 4 : hovered;
			int act = gutil_settled_activate(&menu->sort_settle,
				dpad_apply_ok ? false : input->pointer_valid,
				hovered, &focused, input->pick && !dir && !ptr_edge,
				input->pick, GUTIL_SETTLE_NONE, 0u);
			apply = act == 4;
			back = act == 5;
		} else {
			apply = input->pick && !dir && (!pointer_owner
				|| gutil_button_hit(&L.apply, input->pointer_x, input->pointer_y));
			back = input->pick && !dir && pointer_owner
				&& gutil_button_hit(&L.back, input->pointer_x, input->pointer_y);
		}
		if(back) {
			menu->sort_open = false;
			/* The panel's own Back control is a successful return, not a page
			 * change: spec's "Back on successful return/resume". Before this
			 * it fell through to the panel-change cue and aliased category. */
			menu->sort_back = true;
			menu->sort_settle = (struct gutil_settle){0};
			menu->settle_valid = false;
			menu->settle_control_valid = false;
		} else if(apply && !sorting && menu->sort_owner) {
			menu->send_failed = !client_session_sort_request(menu->sort_owner, window,
				menu->sort_operation, gstate.remote_session,
				time_get(), send, user);
			if(!menu->send_failed) {
				menu->sort_open = false;
				menu->sort_focus = false;
				menu->sort_settle = (struct gutil_settle){0};
				menu->settle_valid = false;
				menu->settle_control_valid = false;
			}
		}
		return false;
	}
	if(entry_hit) menu->sort_focus = true;
	else if((pointer_owner && pointer_moved)
			|| (!input->pointer_valid && menu->settle_valid))
		menu->sort_focus = false;
	if(menu->sort_focus && sort_supported) {
		menu->pointer_available = input->pointer_valid;
		menu->pointer_x = input->pointer_x; menu->pointer_y = input->pointer_y;
		menu->pointer_angle = input->pointer_angle;
		int escape_dir = (input->down - input->up) ? (input->down - input->up)
			: 2 * (input->right - input->left);
		int escape_step = gutil_menu_repeat_step(&menu->repeat, escape_dir, dt);
		if(escape_step == 1 || escape_step == 2 || escape_step == -2) {
			menu->sort_focus = false;
			return false;
		} else {
			bool can_open = input->pick
				&& !input->up && !input->down && !input->left && !input->right;
			if(menu->live_count) {
				bool raw_entry_hit = input->pointer_valid
					&& gutil_button_hit(&entry, input->pointer_x, input->pointer_y);
				/* Locked views route pointer clicks on Sort through
				 * container_menu_control_press (settled-pointer rule);
				 * allow D-pad A when D-pad owns focus (!pointer_owner),
				 * pointer is not over Sort, and this is neither an arrival
				 * nor a loss edge frame. */
				if(pointer_owner || raw_entry_hit
				   || (input->pointer_valid != menu->settle_valid))
					can_open = false;
			} else if(pointer_owner && !entry_hit) {
				can_open = false;
			}
			if(can_open)
				container_menu_sort_open_panel(menu, slots, count, wc);
			return false;
		}
	} else {
		size_t before = menu->selected;
		struct gutil_menu_repeat probe = menu->repeat;
		int nav_dir = (input->up || input->down) ? input->down - input->up
			: 2 * (input->right - input->left);
		int nav_step = gutil_menu_repeat_step(&probe, nav_dir, dt);
		container_menu_focus_step(menu, slots, count, x, y, input, dt);
		if(sort_supported && nav_step == -1 && before == menu->selected
		   && container_menu_live_index(menu, before) < 0
		   && container_menu_neighbor(slots, count, before, -1) == before) {
			menu->sort_focus = true;
			menu->repeat = (struct gutil_menu_repeat){0};
			return false;
		}
	}
	/* Sent sort clicks drain before a user's next mutation. A held cursor is
	 * kept visible; Back uses the existing acknowledged safe-return path. */
	if((sorting || wc->sort.status == WINDOW_SORT_INTERRUPTED)
	   && windowc_actions_pending(wc)) return false;
	/* Await the authoritative transfer before another item action. Back and
	 * navigation remain responsive; each physical press sends at most once. */
	if(wc->quick_pending) return false;

	/* The same local prediction/transaction is used by both providers. */
	if(input->drop) {
		menu->send_failed = menu->server_wait = false;
		if(inventory_get_picked_item(windowc_get_latest(wc), NULL)) {
			uint16_t action;
			if(!windowc_new_drop_action(wc, &action, false)) {
				menu->send_failed = true;
				menu->server_wait = wc->correction_pending || wc->transaction_reply_pending;
			} else if(!send(user, &(struct server_rpc) {
				.type = SRPC_WINDOW_DROP,
				.payload.window_drop = {.window = window, .right = false,
					.action_id = action},
			})) {
				windowc_cancel_unsent(wc, action);
				menu->send_failed = true;
			} else windowc_get_latest(wc)->revision.sent = true;
		}
		return false;
	}
	bool pick = input->pick;
	bool split = input->split;
	bool quick = input->quick_move;
	if(!pick && !split && !quick)
		return false;
	if(menu->live_count) {
		/* Round 2: the pointer rule (container_menu.h). settle_valid /
		 * settle_hit still describe the END of the previous step here;
		 * container_menu_step refreshes them after this function. */
		if(input->up || input->down || input->left || input->right)
			return false; /* R-B */
		if(input->pointer_valid) {
			int on = container_menu_slot_at(menu, slots, count, x, y,
				input->pointer_x, input->pointer_y);
			if(!menu->settle_valid || on < 0 || on != menu->settle_hit)
				return false; /* just back, on no slot, or not rested there */
			if(menu->selected != (size_t)on)
				menu->live_return = 0;
			menu->selected = (size_t)on;
			menu->selection_origin = GUTIL_MENU_ORIGIN_POINTER;
		} else if(menu->settle_valid)
			return false; /* the frame the pointer was lost */
	} else {
	int hovered=menu->pointer_available?menu->pointer_hit:GUTIL_MENU_TARGET_NONE;
	struct gutil_menu_decision decision=gutil_menu_activate_decide(
		(struct gutil_menu_activate_state){
			.pressed=true,
			.navigated=input->up||input->down||input->left||input->right,
			.pointer_valid=menu->pointer_available,
			.selection_origin=menu->selection_origin,
			.hovered=hovered,
			.hovered_enabled=hovered>=0&&hovered<(int)count
				&&inventory_slot_valid(windowc_get_latest(wc),slots[hovered].slot),
			.selected=(int)menu->selected,
			.selected_enabled=menu->selected<count
				&&inventory_slot_valid(windowc_get_latest(wc),slots[menu->selected].slot),
		});
	menu->selected=(size_t)decision.selected;
	menu->selection_origin=decision.selection_origin;
	if(decision.action!=GUTIL_MENU_ACTIVATE)
		return false;
	}
	menu->send_failed = menu->server_wait = false;
	menu->return_blocked = false;
	size_t slot = slots[menu->selected].slot;
	if(!inventory_slot_valid(windowc_get_latest(wc), slot))
		return false;
	uint16_t action;
	struct item_data held_before = windowc_get_latest(wc)->picked_item;
	struct item_data expected = windowc_get_latest(wc)->items[slot];
	struct item_data slot_before = expected;
	if(quick && (!expected.id
		|| inventory_get_picked_item(windowc_get_latest(wc), NULL)))
		return false;
	if(!(quick ? windowc_new_quick_action(wc, &action, slot)
		: windowc_new_action(wc, &action, !pick, slot))) {
		menu->send_failed = true;
		/* Refused locally while the server still owes the correction that
		 * follows a rejection (NetServerHandler.java:508-516), not a send. */
		menu->server_wait = wc->correction_pending || wc->transaction_reply_pending;
		return false;
	}
	expected = windowc_get_latest(wc)->revision.expected;
	if(!send(user, &(struct server_rpc) {
		.type = SRPC_WINDOW_CLICK,
		.payload.window_click.window = window,
		.payload.window_click.action_id = action,
		.payload.window_click.right_click = !quick && !pick,
		.payload.window_click.quick_move = quick,
		.payload.window_click.expected = expected,
		.payload.window_click.slot = slot,
	})) {
		windowc_cancel_unsent(wc, action);
		menu->send_failed = true;
	} else {
		struct inventory* latest = windowc_get_latest(wc);
		latest->revision.sent = true;
		/* A prediction that moves nothing arms nothing (an empty-slot or
		 * blocked click stays silent). A prediction that DOES move something
		 * only ARMS this action's approved cue here -- container_menu_item_cue
		 * plays it when that action's authoritative accept lands, so a
		 * submitted-but-uncommitted or rejected transfer is never confirmed.
		 * (Before this the successful-action confirmation cue was played
		 * straight off the local prediction, for every slot alike.) */
		if(slot_before.id != latest->items[slot].id
		   || slot_before.count != latest->items[slot].count
		   || slot_before.durability != latest->items[slot].durability
		   || held_before.id != latest->picked_item.id
		   || held_before.count != latest->picked_item.count
		   || held_before.durability != latest->picked_item.durability)
			container_menu_cue_arm(menu, wc, action,
				/* The crafting RESULT slot is the one transfer that COMPLETES
				 * a craft (inventory_click_pre's SlotCrafting branch consumes
				 * the grid off exactly this predicate), so it keeps the
				 * approved confirmation cue the base tree played -- "Keep the
				 * approved crafting cues and recipes unchanged"
				 * (sound-events.md), "completed successful craft/sort"
				 * (crafting-chests.md). Every other transfer owes ITEM. */
				inventory_click_is_craft_output(wc->type, slot)
					? MENU_SOUND_SELECT : MENU_SOUND_ITEM);
	}
	return false;
}

/* Compare semantic focus once, including Sort entry/exit and pointer changes.
 * Sort COMPLETION is not declared here: it is owned by the authoritative sort
 * executor (client_session_sort_tick), which plays the confirmation cue on the
 * committing reply; rejection and interruption stay silent. */
bool container_menu_step(struct container_menu* menu,
	const struct container_slot* slots, size_t count, int x, int y,
	struct window_container* wc, uint8_t window,
	const struct container_input* input, float dt,
	container_send_fn send, void* user) {
	/* Clear any stale Sort state when this window does not allow Sort
	 * (disabled, unsupported window type, or local minecart chest). */
	if(!container_menu_sort_enabled(menu, wc)
	   || container_menu_sort_is_minecart(menu, wc, (int)window))
		menu->sort_open = menu->sort_focus = false;
	size_t selected = menu->selected;
	bool sort_focus = menu->sort_focus;
	bool sort_open = menu->sort_open;
	unsigned operation = menu->sort_operation;
	/* Resolve an outstanding transfer BEFORE this frame's own input, so the
	 * commit cue is attributed to the frame its accept arrived in even when
	 * the player is idle, suspended or closing the window. */
	container_menu_item_cue(menu, wc);
	bool closed = container_menu_step_inner(menu, slots, count, x, y, wc,
		window, input, dt, send, user);
	/* Round 2, the pointer rule's memory: what the pointer is on at the end
	 * of THIS step, whichever way the step returned. A pointer the caller
	 * consumed (a row or tab press) reads as "not on screen". */
	menu->settle_valid = input->pointer_valid && !input->suspended && wc
		&& count;
	menu->settle_hit = menu->settle_valid ? container_menu_slot_at(menu, slots,
		count, x, y, input->pointer_x, input->pointer_y) : -1;
	bool sort_back = menu->sort_back;
	menu->sort_back = false;
	if(wc && count && !input->suspended && !input->close && !closed
	   && (sort_open != menu->sort_open || sort_focus != menu->sort_focus
		|| ((menu->sort_open || menu->sort_focus) ? operation != menu->sort_operation
			: selected != menu->selected)))
		audio_menu_event(sort_back ? MENU_SOUND_BACK
			: sort_open != menu->sort_open ? MENU_SOUND_SECTION : MENU_SOUND_FOCUS,
			time_get());
	return closed;
}

/* ---- The container hint row (container_menu.h) ------------------------- */
enum container_row_kind container_row_kind_for(const struct window_container* wc) {
	if(!wc) return CONTAINER_ROW_MACHINE;
	switch(wc->type) {
		case WINDOW_TYPE_INVENTORY: return CONTAINER_ROW_INVENTORY;
		case WINDOW_TYPE_FURNACE:
		case WINDOW_TYPE_DISPENSER: return CONTAINER_ROW_MACHINE;
		default: return CONTAINER_ROW_STORAGE; /* chests, workbench grid */
	}
}

static int container_row_items(enum container_row_kind kind, bool held, bool paged,
	struct gutil_hint_item items[CONTAINER_ROW_ITEMS],
	enum container_row_action actions[CONTAINER_ROW_ITEMS]) {
	int n = 0;
#define ROW_ITEM(role, text, prio, kept, act) do { \
		items[n] = (struct gutil_hint_item) {.roles = {(role)}, .role_count = 1, \
			.label = (text), .priority = (prio), .keep = (kept)}; \
		actions[n++] = (act); } while(0)
	if(kind == CONTAINER_ROW_INVENTORY)
		ROW_ITEM(IB_GUI_PAGE_SWAP, "Crafting", 2, false, CONTAINER_ROW_PAGE_SWAP);
	ROW_ITEM(IB_GUI_CLICK, held ? "Place" : "Pick", 6, false, CONTAINER_ROW_PICK);
	ROW_ITEM(IB_GUI_SPLIT, held ? "One" : "Split", 5, false, CONTAINER_ROW_SPLIT);
	if(kind == CONTAINER_ROW_MANUAL) {
		/* Astra ruling 6 Q1: the third cell SWAPS (Quick Move <-> Drop). */
		if(held) ROW_ITEM(IB_GUI_DROP, "Drop", 4, false, CONTAINER_ROW_DROP);
		else ROW_ITEM(IB_GUI_QUICK_MOVE, "Quick Move", 4, false, CONTAINER_ROW_QUICK);
		ROW_ITEM(IB_INVENTORY, "Recipes", 0, true, CONTAINER_ROW_CLOSE);
		return n;
	}
	if(kind != CONTAINER_ROW_INVENTORY && !held)
		ROW_ITEM(IB_GUI_QUICK_MOVE, "Quick Move", 3, false, CONTAINER_ROW_QUICK);
	if(kind == CONTAINER_ROW_STORAGE && paged) {
		items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_PREVIOUS, IB_GUI_PAGE},
			.role_count = 2, .label = "Section", .priority = 1};
		actions[n++] = CONTAINER_ROW_SECTION;
	}
	/* Drop only while the cursor HOLDS a stack (Astra menu review 2026-09-19
	 * MUST 4: the Remote has no gameplay drop, so the menu must say where it
	 * is). Bound to IB_GUI_DROP, never an atlas cell, so a remap moves it. */
	if(held) ROW_ITEM(IB_GUI_DROP, "Drop", 4, false, CONTAINER_ROW_DROP);
	ROW_ITEM(IB_INVENTORY, "Close", 0, true, CONTAINER_ROW_CLOSE);
#undef ROW_ITEM
	return n;
}

MENU_ONE_COPY int container_row_layout(enum container_row_kind kind, bool held, bool paged,
	const struct input_player_frame* frame, int x, int y, int width, int height,
	struct gutil_hint_row* row, enum container_row_action actions[CONTAINER_ROW_ITEMS]) {
	struct gutil_hint_item items[CONTAINER_ROW_ITEMS];
	int n = container_row_items(kind, held, paged, items, actions);
	if(!frame || !gutil_hint_row_layout(frame, x, y, width, height, height < 480,
		GUTIL_HINT_ALIGN_LEFT, items, n, row)) {
		memset(row, 0, sizeof(*row));
		return 0;
	}
	return row->count;
}

void container_row_draw(enum container_row_kind kind, bool held, bool paged,
	const struct input_player_frame* frame, int x, int y, int width, int height) {
	struct gutil_hint_row row;
	enum container_row_action actions[CONTAINER_ROW_ITEMS];
	if(container_row_layout(kind, held, paged, frame, x, y, width, height, &row, actions))
		gutil_hint_row_draw(&row);
}

static int container_row_apply(enum container_row_action a,
	struct container_input* in);

int container_row_click(enum container_row_kind kind, bool held, bool paged,
	const struct input_player_frame* frame, int x, int y, int width, int height,
	struct container_input* in) {
	if(!in->pick || !in->pointer_valid || in->suspended
	   || in->up || in->down || in->left || in->right)
		return -1;
	struct gutil_hint_row row;
	enum container_row_action actions[CONTAINER_ROW_ITEMS];
	if(!container_row_layout(kind, held, paged, frame, x, y, width, height, &row, actions))
		return -1;
	int hit = gutil_hint_row_hit(&row, in->pointer_x, in->pointer_y);
	if(hit < 0 || hit >= CONTAINER_ROW_ITEMS) return -1;
	return container_row_apply(actions[hit], in);
}

/* The click sets EXACTLY the action of the cell it hit and clears the
 * others, so the pointer never issues an action the row does not show
 * (the rule the Manual Grid row always had). It acts on the FOCUSED slot:
 * the pointer is consumed so no slot under it is clicked. */
static int container_row_apply(enum container_row_action a,
	struct container_input* in) {
	in->pick = a == CONTAINER_ROW_PICK;
	in->split = a == CONTAINER_ROW_SPLIT;
	in->quick_move = a == CONTAINER_ROW_QUICK;
	in->drop = a == CONTAINER_ROW_DROP;
	in->close = a == CONTAINER_ROW_CLOSE;
	in->page_swap = a == CONTAINER_ROW_PAGE_SWAP;
	in->page = a == CONTAINER_ROW_SECTION;
	in->previous = false;
	in->pointer_valid = false;
	return (int)a;
}

/* ---- UI card 02: the locked row (container_menu.h) ----------------------- */
static int container_row_items_locked(enum container_row_kind kind, bool held,
	bool paged, const char* paged_label, const struct input_player_frame* frame,
	struct gutil_hint_item items[CONTAINER_ROW_LOCKED_ITEMS],
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS]) {
	int n = 0;
#define ROW_ITEM(role, text, prio, kept, act) do { \
		items[n] = (struct gutil_hint_item) {.roles = {(role)}, .role_count = 1, \
			.label = (text), .priority = (prio), .keep = (kept)}; \
		actions[n++] = (act); } while(0)
	/* Move = the bindings that move the highlight here, as the owner has
	 * them: one glyph when all four resolve to the same cell (the whole
	 * D-pad), else the Left and Up bindings (a hint cell holds two). */
	bool one = frame && frame->glyphs[IB_GUI_UP] == frame->glyphs[IB_GUI_DOWN]
		&& frame->glyphs[IB_GUI_UP] == frame->glyphs[IB_GUI_LEFT]
		&& frame->glyphs[IB_GUI_UP] == frame->glyphs[IB_GUI_RIGHT];
	items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_LEFT, IB_GUI_UP},
		.role_count = one ? 1 : 2, .label = "Move", .priority = 0};
	actions[n++] = CONTAINER_ROW_MOVE;
	if(kind == CONTAINER_ROW_INVENTORY)
		ROW_ITEM(IB_GUI_PAGE_SWAP, "Crafting", 2, false, CONTAINER_ROW_PAGE_SWAP);
	ROW_ITEM(IB_GUI_CLICK, held ? "Place" : "Pick", 6, false, CONTAINER_ROW_PICK);
	ROW_ITEM(IB_GUI_SPLIT, held ? "One" : "Split", 1, false, CONTAINER_ROW_SPLIT);
	if(kind == CONTAINER_ROW_MANUAL) {
		if(held) ROW_ITEM(IB_GUI_DROP, "Drop", 4, false, CONTAINER_ROW_DROP);
		else ROW_ITEM(IB_GUI_QUICK_MOVE, "Quick move", 4, false, CONTAINER_ROW_QUICK);
		ROW_ITEM(IB_INVENTORY, "Recipes", 0, true, CONTAINER_ROW_CLOSE);
		return n;
	}
	if(kind != CONTAINER_ROW_INVENTORY && !held)
		ROW_ITEM(IB_GUI_QUICK_MOVE, "Quick move", 3, false, CONTAINER_ROW_QUICK);
	if(kind == CONTAINER_ROW_STORAGE && paged) {
		items[n] = (struct gutil_hint_item) {.roles = {IB_GUI_PREVIOUS, IB_GUI_PAGE},
			.role_count = 2, .label = paged_label ? paged_label : "Tab",
			.priority = 5};
		actions[n++] = CONTAINER_ROW_SECTION;
	}
	if(held) ROW_ITEM(IB_GUI_DROP, "Drop", 4, false, CONTAINER_ROW_DROP);
	ROW_ITEM(IB_INVENTORY, "Close", 0, true, CONTAINER_ROW_CLOSE);
#undef ROW_ITEM
	return n;
}

int container_row_layout_locked(enum container_row_kind kind, bool held,
	bool paged, const struct input_player_frame* frame, int x, int y, int width,
	int height, struct gutil_hint_row* row,
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS]) {
	/* The pane's gameplay hint strip is the row's safe rectangle. */
	struct gutil_button_bounds band = screen_ingame_row_band(width, height);
	band.x += x;
	band.y += y;
	return container_row_layout_band(kind, held, paged, NULL, frame, band,
		screen_ingame_split_pane(height), row, actions);
}

MENU_ONE_COPY int container_row_layout_band(enum container_row_kind kind, bool held,
	bool paged, const char* paged_label, const struct input_player_frame* frame,
	struct gutil_button_bounds band, bool split, struct gutil_hint_row* row,
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS]) {
	struct gutil_hint_item items[CONTAINER_ROW_LOCKED_ITEMS];
	int n = container_row_items_locked(kind, held, paged, paged_label, frame,
		items, actions);
	if(!frame || !gutil_hint_row_layout_locked(frame, band, split,
		GUTIL_HINT_ALIGN_CENTRE, items, n, 1u << 0 /* Move */, row)) {
		memset(row, 0, sizeof(*row));
		return 0;
	}
	return row->count;
}

void container_row_draw_locked(enum container_row_kind kind, bool held,
	bool paged, const struct input_player_frame* frame, int x, int y, int width,
	int height) {
	struct gutil_hint_row row;
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS];
	if(container_row_layout_locked(kind, held, paged, frame, x, y, width,
		height, &row, actions))
		gutil_hint_row_draw(&row);
}

int container_row_hit_locked(enum container_row_kind kind, bool held,
	bool paged, const struct input_player_frame* frame, int x, int y, int width,
	int height, float px, float py,
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS]) {
	struct gutil_hint_row row;
	if(!container_row_layout_locked(kind, held, paged, frame, x, y, width,
		height, &row, actions))
		return -1;
	/* gutil_hint_row_hit never returns a legend cell (Move). */
	int hit = gutil_hint_row_hit(&row, px, py);
	if(hit < 0 || hit >= CONTAINER_ROW_LOCKED_ITEMS
	   || actions[hit] == CONTAINER_ROW_MOVE)
		return -1;
	return hit;
}

void container_row_apply_locked(enum container_row_action action,
	struct container_input* in) {
	container_row_apply(action, in);
	/* A hint cell is never a slot click (the pointer rule). */
	in->pick = in->split = in->quick_move = false;
}

/* ---- UI card 02 round 2: the pointer rule for non-slot controls ---------- */
int container_menu_control_press(struct container_menu* menu,
	const struct container_input* in, int control) {
	bool valid = in->pointer_valid && !in->suspended;
	if(!valid || control < 0)
		control = CONTAINER_CONTROL_NONE;
	bool settled = valid && menu->settle_control_valid
		&& control != CONTAINER_CONTROL_NONE
		&& control == menu->settle_control;
	menu->settle_control_valid = valid;
	menu->settle_control = control;
	if(!settled || !in->pick || in->up || in->down || in->left || in->right)
		return CONTAINER_CONTROL_NONE;
	return control;
}

void container_menu_label(const struct container_menu* menu,
	struct window_container* wc, size_t slot, char* label, size_t capacity) {
	struct inventory* inv = windowc_get_latest(wc);
	struct item_data item;
	bool held = inventory_get_picked_item(inv, &item);
	label[0] = '\0';
	if(menu->suspended) { snprintf(label, capacity, "Reconnect controller"); return; }
	if(wc->sort.status == WINDOW_SORT_RUNNING || wc->sort.status == WINDOW_SORT_ADMISSION) {
		snprintf(label, capacity, "Sorting..."); return;
	}
	if(wc->sort.status == WINDOW_SORT_INTERRUPTED && !held) {
		snprintf(label, capacity, "Sort interrupted"); return;
	}
	if(menu->close_requested) { snprintf(label, capacity, "Returning held item..."); return; }
	if(menu->return_blocked) { snprintf(label, capacity, "Inventory full. Place item or Drop."); return; }
	if(wc->quick_pending) {
		snprintf(label, capacity, "Moving...");
		return;
	}
	/* A refusal while the server still owes its correction is a wait, not a
	 * failed send; once the correction lands the refusal is moot. */
	bool waiting = menu->send_failed && menu->server_wait;
	if(waiting && (wc->correction_pending || wc->transaction_reply_pending)) {
		snprintf(label, capacity, "Waiting for server..."); return;
	}
	bool failed = menu->send_failed && !waiting;
	if(!held && !inventory_get_slot(inv, slot, &item) && !failed)
		return;
	if(failed)
		snprintf(label, capacity, "Action not sent. Try again.");
	else {
		/* PARITY-TEXT: Beta's tooltip name [GuiContainer.java:67]; a name
		 * en_US.lang lacks is "" and Beta draws no tooltip [:68]. */
		struct item* def = item_get(&item);
		const char* name = def ? item_display_name(&item) : "Unknown";
		if(!name[0])
			return;
		if(def && def->has_damage && def->max_damage && item.durability)
			snprintf(label, capacity, "%s%s - Wear %u / %u", held ? "Holding: " : "",
				name, (unsigned)item.durability, (unsigned)def->max_damage);
		else
			snprintf(label, capacity, "%s%s", held ? "Holding: " : "", name);
	}
}

void container_menu_item_name(const struct container_menu* menu, uint8_t window,
	size_t slot, int width) {
	char label[128];
	container_menu_label(menu, gstate.players[0].windows[window], slot, label, sizeof(label));
	int scale = 8 * GFX_GUI_SCALE;
	while(strlen(label) && gutil_font_width(label, scale) > width - 272)
		label[strlen(label) - 1] = '\0';
	gutil_text((width - gutil_font_width(label, scale)) / 2,
		16 * GFX_GUI_SCALE, label, scale, true);
}

/* Milestone 2 #66: Inventory & Chest Sort UI unparked as a documented addition
 * (single & large wooden chests 63/90 and player main inventory 45; hotbar,
 * armor, crafting grid/output and local minecart chests are excluded). */
#ifndef CONTAINER_MENU_SORT_UI
#define CONTAINER_MENU_SORT_UI 1
#endif
bool container_menu_sort_supported(const struct window_container* wc) {
#if CONTAINER_MENU_SORT_UI
	return wc && ((wc->type == WINDOW_TYPE_CHEST && (wc->slot_count == 63 || wc->slot_count == 90))
		|| (wc->type == WINDOW_TYPE_INVENTORY && wc->slot_count == 45));
#else
	(void)wc;
	return false;
#endif
}

static bool container_menu_sort_is_minecart(const struct container_menu* menu,
	const struct window_container* wc, int window) {
	if(gstate.remote_session || !wc || wc->type != WINDOW_TYPE_CHEST
	   || wc->slot_count != CHEST_SIZE)
		return false;
	if(menu && menu->sort_owner
	   && menu->sort_owner->windows[WINDOWC_MINECART_CHEST] == wc)
		return true;
	return window == WINDOWC_MINECART_CHEST;
}

bool container_menu_sort_enabled(const struct container_menu* menu,
	const struct window_container* wc) {
	return menu && !menu->sort_disabled && container_menu_sort_supported(wc)
		&& !container_menu_sort_is_minecart(menu, wc, -1);
}

void container_menu_sort_open_panel(struct container_menu* menu,
	const struct container_slot* slots, size_t count,
	const struct window_container* wc) {
	if(!menu || !wc)
		return;
	unsigned first = wc->type == WINDOW_TYPE_INVENTORY ? 2u : 0u;
	menu->sort_open = true;
	menu->sort_focus = true;
	if(slots && count && menu->selected < count
	   && wc->slot_count >= 36
	   && slots[menu->selected].slot < wc->slot_count - 36)
		menu->sort_operation = first;
	else
		menu->sort_operation = 2u;
	menu->repeat = (struct gutil_menu_repeat){0};
	menu->sort_settle = (struct gutil_settle){0};
	menu->settle_valid = false;
	menu->settle_control_valid = false;
	menu->pointer_on_slot = false;
}

/* Frozen chest.html CSS: lines 10-15, 19, 23, 25; header/menu:146/148/152.
 * Coordinates are physical pixels in a 640x480 (compact 640x240) viewport.
 * Chest bodies share this frozen panel origin; locked views override via
 * sort_entry_* and sort_panel_*. */
void container_menu_sort_layout(struct container_menu* menu, int width, int height,
	const struct window_container* wc) {
	menu->sort_compact = height < 480;
	menu->sort_x = (width - (menu->sort_compact ? 576 : 348)) / 2;
	/* Q7: the 90-slot chest is paged into the 63-slot panel, same origin. */
	(void)wc;
	menu->sort_y = menu->sort_compact ? (height - 240) / 2 + 8 : (height - 480) / 2 + 24;
}

void container_menu_sort_entry_bounds(const struct container_menu* menu,
 const struct window_container* wc, int ox, int oy, struct gutil_button_bounds* out) {
 if(menu->sort_entry_w > 0 && menu->sort_entry_h > 0) {
  *out = (struct gutil_button_bounds){ox + menu->sort_entry_x,
   oy + menu->sort_entry_y, menu->sort_entry_w, menu->sort_entry_h};
  return;
 }
 int width=menu->sort_compact?576:348;
 int entry_width=gutil_font_width("Sort",16)+12;
 *out=(struct gutil_button_bounds){ox+menu->sort_x+width-12-entry_width,oy+menu->sort_y+8,entry_width,24};
 if(wc && wc->type==WINDOW_TYPE_INVENTORY&&!menu->sort_compact){out->x+=12;out->y+=20;}
}

static void sort_popup_layout(const struct container_menu* menu,
	const struct window_container* wc, int ox, int oy, int width, int height,
	const struct input_player_frame* frame, struct sort_popup_layout* L) {
	*L = (struct sort_popup_layout){0};
	L->first = (wc && wc->type == WINDOW_TYPE_INVENTORY) ? 2u : 0u;
	if(menu->sort_panel_w > 0 && menu->sort_panel_h > 0) {
		bool compact = height > 0 ? (height < 480) : menu->sort_compact;
		unsigned choices = 4u - L->first;
		L->locked = true;
		L->x = ox + menu->sort_panel_x;
		L->y = oy + menu->sort_panel_y;
		L->w = menu->sort_panel_w;
		L->h = menu->sort_panel_h;
		L->font = compact ? 14 : 16;
		L->glyph_size = compact ? 20 : 24;
		L->title_x = L->x + (compact ? 12 : 14);
		L->title_y = L->y + (compact ? 6 : 10);
		L->row_y = L->y + (compact ? 22 : 34);
		L->row_h = compact ? 22 : 28;
		L->hint_y = L->row_y + (int)choices * L->row_h + (compact ? 3 : 8);
		int btn_h = compact ? 24 : 28;
		int btn_y = L->hint_y + (compact ? 17 : 26);
		int ggap = compact ? 4 : 6;
		int ag = (frame && frame->glyphs[IB_GUI_CLICK] >= 0)
			? gutil_prompt_glyph_width(frame->glyphs[IB_GUI_CLICK], L->glyph_size) + ggap : 0;
		int bg = (frame && frame->glyphs[IB_INVENTORY] >= 0)
			? gutil_prompt_glyph_width(frame->glyphs[IB_INVENTORY], L->glyph_size) + ggap : 0;
		int aw = ag + gutil_font_width("Apply", L->font) + (compact ? 12 : 16);
		int bw = bg + gutil_font_width("Back", L->font) + (compact ? 12 : 16);
		int mid_gap = compact ? 16 : 20;
		int total = aw + mid_gap + bw;
		int ax = L->x + (L->w - total) / 2;
		L->apply = (struct gutil_button_bounds){ax, btn_y, aw, btn_h};
		L->back = (struct gutil_button_bounds){ax + aw + mid_gap, btn_y, bw, btn_h};
		return;
	}
	/* Legacy chest/inventory fallback (Q7 paged: 320 tall max, never 428). */
	L->locked = false;
	L->x = ox + menu->sort_x;
	L->y = oy + menu->sort_y;
	L->w = menu->sort_compact ? 576 : 348;
	L->h = menu->sort_compact ? 188 : 320;
	L->font = 16;
	L->glyph_size = 32;
	L->title_x = L->x + 12;
	L->title_y = L->y + 8;
	L->row_y = L->y + 32;
	L->row_h = 28;
	L->hint_y = L->y + 40 + (int)(4u - L->first) * 28;
	int fy = menu->sort_compact ? L->y + 191 : L->y + 326;
	int aw = 36 + gutil_font_width("Apply", 16), bw = 36 + gutil_font_width("Back", 16);
	int viewport_x = ox + (width > 0 ? (width - 640) / 2
		: (menu->sort_x - (menu->sort_compact ? 32 : 146)));
	int left = viewport_x + (menu->sort_compact ? 24 : 12);
	int gap = ((menu->sort_compact ? 592 : 616) - aw - bw - 8) / 3;
	int ax = left + gap, bx = ax + aw + 8 + gap;
	L->apply = (struct gutil_button_bounds){ax, fy, aw, 32};
	L->back = (struct gutil_button_bounds){bx, fy, bw, 32};
}

void container_menu_sort_popup_bounds(const struct container_menu* menu,
	const struct window_container* wc, int ox, int oy, int width, int height,
	struct gutil_button_bounds* out) {
	if(!out) return;
	*out = (struct gutil_button_bounds){0};
	if(!menu || !wc) return;
	struct sort_popup_layout L;
	sort_popup_layout(menu, wc, ox, oy, width, height, NULL, &L);
	*out = (struct gutil_button_bounds){L.x, L.y, L.w, L.h};
}

/* ---- Inventory-Sort helpers for recipe_station (recipe_browser.c) --------
 * Full screen (L.right = {ox+289, oy+58, 316, 296}):
 *   Sort button sits right-aligned beside "Crafting" above the 2x2 output
 *   slot at {ox + 593 - sw, oy + 109, sw, 24} (11 px below title_right,
 *   38 px right of "Crafting", 29 px above output -- zero overlap).
 * Split pane (L.right = {ox+289, oy+22, 319, 158}, oy += 12 in upper pane):
 *   Sort button sits right-aligned in L.right's title row at
 *   {ox + 601 - sw, oy + 24, sw, 17} (137 px right of "Inventory", 1 px
 *   above the bag slots -- zero overlap). */
void container_menu_sort_station_layout(struct container_menu* menu, int width,
	int height, unsigned pane, const struct window_container* wc) {
	if(!menu) return;
	menu->sort_compact = height < 480;
	if(!container_menu_sort_enabled(menu, wc) || wc->type != WINDOW_TYPE_INVENTORY) {
		menu->sort_entry_x = menu->sort_entry_y = menu->sort_entry_w = menu->sort_entry_h = 0;
		menu->sort_panel_x = menu->sort_panel_y = menu->sort_panel_w = menu->sort_panel_h = 0;
		menu->sort_entry_font = 0;
		return;
	}
	bool full = height >= 480;
	int ox = (width - 640) / 2;
	int oy = (height - (full ? 480 : 240)) / 2;
	if(full) {
		int sw = gutil_font_width("Sort", 16) + 12;
		menu->sort_entry_x = ox + 593 - sw;
		menu->sort_entry_y = oy + 109;
		menu->sort_entry_w = sw;
		menu->sort_entry_h = 24;
		menu->sort_entry_font = 16;
		menu->sort_panel_x = ox + 146;
		menu->sort_panel_y = oy + 106;
		menu->sort_panel_w = 348;
		menu->sort_panel_h = 168;
	} else {
		int pane_dy = pane == 1u ? 12 : 0; /* RECIPE_STATION_R20_UPPER_DY */
		int sw = gutil_font_width("Sort", 14) + 10;
		menu->sort_entry_x = ox + 597 - sw;
		menu->sort_entry_y = oy + pane_dy + 24;
		menu->sort_entry_w = sw;
		menu->sort_entry_h = 17;
		menu->sort_entry_font = 14;
		int by = oy + (pane == 1u ? 24 : 12);
		menu->sort_panel_x = ox + 146;
		menu->sort_panel_y = by + 20;
		menu->sort_panel_w = 348;
		menu->sort_panel_h = 124;
	}
}

bool container_menu_sort_station_step(struct container_menu* menu,
	struct client_session* owner, const struct container_slot* slots,
	size_t count, int width, int height, unsigned pane,
	struct window_container* wc, uint8_t window,
	const struct container_input* input, float dt,
	container_send_fn send, void* user, bool* slots_focus) {
	if(!menu || !wc || !input || !send)
		return false;
	menu->sort_owner = owner;
	container_menu_sort_station_layout(menu, width, height, pane, wc);
	if(!container_menu_sort_enabled(menu, wc) || wc->type != WINDOW_TYPE_INVENTORY) {
		menu->sort_open = menu->sort_focus = false;
		return false;
	}
	bool sorting = wc->sort.status == WINDOW_SORT_RUNNING
		|| wc->sort.status == WINDOW_SORT_ADMISSION;
	bool activity = input->suspended || input->close || input->pick
		|| input->split || input->drop || input->quick_move || input->page
		|| input->previous || input->page_swap || input->up || input->down
		|| input->left || input->right;
	if(sorting && activity)
		windowc_sort_interrupt(wc);

	if(menu->sort_open) {
		container_menu_step(menu, slots, count, 0, 0, wc, window, input, dt, send, user);
		return true;
	}

	struct gutil_button_bounds entry;
	container_menu_sort_entry_bounds(menu, wc, 0, 0, &entry);
	bool ptr = !input->suspended && input->pointer_valid
		&& input->pointer_x >= 0 && input->pointer_x < width
		&& input->pointer_y >= 0 && input->pointer_y < height;
	bool on_entry = ptr && gutil_button_hit(&entry, input->pointer_x, input->pointer_y);
	int pressed = container_menu_control_press(menu, input,
		on_entry ? 0 : CONTAINER_CONTROL_NONE);
	if(pressed == 0 && !input->close && !input->suspended && !menu->close_requested) {
		if(slots_focus) *slots_focus = true;
		container_menu_sort_open_panel(menu, slots, count, wc);
		audio_menu_event(MENU_SOUND_SECTION, time_get());
		return true;
	}
	if(on_entry) {
		if(!menu->sort_focus) {
			menu->sort_focus = true;
			if(slots_focus) *slots_focus = true;
			audio_menu_event(MENU_SOUND_FOCUS, time_get());
		}
		if(input->pick) {
			/* Unsettled arrival press on Sort: consume so nothing underneath acts. */
			menu->pointer_available = true;
			menu->pointer_x = input->pointer_x;
			menu->pointer_y = input->pointer_y;
			menu->pointer_angle = input->pointer_angle;
			return true;
		}
	}
	if(menu->sort_focus) {
		if(input->close || input->page_swap || input->page != input->previous) {
			menu->sort_focus = false;
			return false;
		}
		bool ptr_moved = ptr && (!menu->pointer_available
			|| input->pointer_x != menu->pointer_x
			|| input->pointer_y != menu->pointer_y);
		if(!on_entry && (ptr_moved || (!ptr && menu->pointer_available))) {
			menu->sort_focus = false;
			return false;
		}
		container_menu_step(menu, slots, count, 0, 0, wc, window, input, dt, send, user);
		return true;
	}
	return false;
}

void container_menu_sort_station_render(const struct container_menu* menu,
	struct window_container* wc, int width, int height, unsigned pane,
	const struct input_player_frame* frame) {
	if(!menu || !wc || !container_menu_sort_enabled(menu, wc)
	   || wc->type != WINDOW_TYPE_INVENTORY) return;
	struct container_menu layout = *menu;
	if(layout.sort_entry_w <= 0 || layout.sort_compact != (height < 480))
		container_menu_sort_station_layout(&layout, width, height, pane, wc);
	container_menu_sort_render(&layout, wc, 0, 0, width, height, frame);
}

/* Frozen chest.html:10-24,146,152. Chest presentation only. */
void container_chest_panel(int x, int y, int w, int h) {
	/* Plain pack paper with its container frame, never slot/widget strips. */
	gfx_bind_texture(&texture_gui_chest);
	gutil_texquad(x, y, 8, 4, 16, 8, w, h);
	gutil_texquad(x, y, 0, 0, 3, 3, 6, 6);
	gutil_texquad(x + 6, y, 3, 0, 170, 3, w - 12, 6);
	gutil_texquad(x + w - 6, y, 173, 0, 3, 3, 6, 6);
	gutil_texquad(x, y + 6, 0, 3, 3, 216, 6, h - 12);
	gutil_texquad(x + w - 6, y + 6, 173, 3, 3, 216, 6, h - 12);
	gutil_texquad(x, y + h - 6, 0, 219, 3, 3, 6, 6);
	gutil_texquad(x + 6, y + h - 6, 3, 219, 170, 3, w - 12, 6);
	gutil_texquad(x + w - 6, y + h - 6, 173, 219, 3, 3, 6, 6);
}

void container_chest_header_rects(int x, int y, int width, const char* title,
	struct gutil_button_bounds* out) {
	out[0] = (struct gutil_button_bounds){x + 12, y + 8, 24, 24};
	out[1] = (struct gutil_button_bounds){x + 40, y + 8,
		gutil_font_width(title, 16), 24};
	out[2] = (struct gutil_button_bounds){out[1].x + out[1].width + 4, y + 8, 24, 24};
	int sw = gutil_font_width("Sort", 16) + 12;
	out[3] = (struct gutil_button_bounds){x + width - 12 - sw, y + 8, sw, 24};
}

void container_menu_arrow(const struct gutil_button_bounds* r, const char* arrow) {
	gutil_text_rgb(r->x + (r->width - gutil_font_width(arrow, 16)) / 2,
		r->y + (r->height - 16) / 2, arrow, 16, false, GUTIL_INK_RGB);
}

void container_chest_header_paged(int x, int y, int width, const char* title,
	bool paged, const struct input_player_frame* frame) {
	struct gutil_button_bounds r[4];
	container_chest_header_rects(x, y, width, title, r);
	(void)frame;
	gutil_text_rgb(r[1].x, r[1].y + 4, title, 16, false, GUTIL_INK_RGB);
	if(!paged) return;
	/* Maintainer 2026-10-31 (Q2): plain arrows, no button glyph, on the same
	 * pointer targets; the Section L+R prompt lives in the bottom row. */
	container_menu_arrow(&r[0], "<");
	container_menu_arrow(&r[2], ">");
}

const char* container_chest_title(const struct container_menu* menu,
	const struct window_container* wc) {
	if(!wc || wc->slot_count != 90 || !menu || menu->page_count <= 1) return "Chest";
	return menu->page ? "Chest 2" : "Chest 1";
}

void container_chest_slot(int x, int y) {
	gfx_bind_texture(&texture_gui_chest);
	gutil_texquad(x - 2, y - 2, 7, 17, 18, 18, 36, 36);
}

void container_chest_info(int x, int y, int width, int bag, const char* text) {
	bool compact = bag > 0;
	char lines[128];
	snprintf(lines, sizeof(lines), "%s", text);
	int count = 0;
	char* line = lines;
	while(*line) {
		char* end = line;
		char* space = NULL;
		while(*end) {
			char saved = end[1]; end[1] = '\0';
			bool fits = gutil_font_width(line, 16) <= width;
			end[1] = saved;
			if(!fits) break;
			if(*end == ' ') space = end;
			end++;
		}
		if(*end) {
			if(space) end = space;
			/* Every word in the native label fits these columns. */
			if(end == line) end++;
			if(*end) *end++ = '\0';
		}
		count++;
		line = end;
	}
	if(compact && bag > count * 20) y += (bag - count * 20) / 2; /* centred in the bag */
	line = lines;
	for(int k = 0; k < count; k++) {
		gutil_text_rgb(x, y + k * 20, line, 16, !compact,
			compact ? 64 : 255, compact ? 64 : 255, compact ? 64 : 255);
		line += strlen(line) + 1;
	}
}

/* Player 1's full-viewport container screens: the bottom row for `window`. */
void container_menu_row(uint8_t window) {
	struct window_container* wc = gstate.players[0].windows[window];
	if(!wc) return;
	struct input_player_frame frame;
	input_prompt_frame(0, &frame);
	enum container_row_kind kind = container_row_kind_for(wc);
	container_row_draw(kind, inventory_get_picked_item(windowc_get_latest(wc), NULL),
		kind == CONTAINER_ROW_STORAGE, &frame, 0, 0, gfx_width(), gfx_height());
}

static void sort_bevel_plate(const struct gutil_button_bounds* r, bool lit) {
	const struct menu_material* mat = menu_material_get();
	int e = GFX_GUI_SCALE;
	const uint8_t* face = lit ? mat->tab_open : mat->panel;
	gfx_texture(false);
	gutil_texquad_col(r->x, r->y, 0, 0, 0, 0, r->width, r->height,
		mat->shadow[0], mat->shadow[1], mat->shadow[2], 255);
	gutil_texquad_col(r->x + e, r->y + e, 0, 0, 0, 0, r->width - e, r->height - e,
		mat->light[0], mat->light[1], mat->light[2], 255);
	gutil_texquad_col(r->x + e, r->y + e, 0, 0, 0, 0, r->width - 2 * e, r->height - 2 * e,
		face[0], face[1], face[2], 255);
	gfx_texture(true);
}

static void sort_draw_action_button(const struct gutil_button_bounds* r,
	const struct input_player_frame* frame, enum input_button role,
	const char* label, int font, int glyph_size, bool disabled, bool hovered) {
	const struct menu_material* mat = menu_material_get();
	sort_bevel_plate(r, hovered && !disabled);
	int cell = frame ? frame->glyphs[role] : -1;
	int ggap = font <= 14 ? 4 : 6;
	int gw = cell >= 0 ? gutil_prompt_glyph_width(cell, glyph_size) : 0;
	int lw = gutil_font_width(label, font);
	int content_w = (gw ? gw + ggap : 0) + lw;
	int cx = r->x + (r->width - content_w) / 2;
	if(gw) {
		int gy = r->y + (r->height - glyph_size) / 2;
		gutil_prompt_glyph_gray(cx, gy, glyph_size, cell, disabled ? 140 : 255);
		cx += gw + ggap;
	}
	int ty = r->y + (r->height - font) / 2;
	if(ty < r->y + 1) ty = r->y + 1;
	if(disabled) {
		uint8_t dim = mat->ink[0] > 128 ? 160 : 128;
		gutil_text_rgb(cx, ty, label, font, false, dim, dim, dim);
	} else {
		gutil_text_rgb(cx, ty, label, font, false, GUTIL_INK_RGB);
	}
	if(hovered && !disabled)
		gutil_menu_focus_border(r);
}

void container_menu_sort_render(const struct container_menu* menu, struct window_container* wc,
	int ox, int oy, int width, int height, const struct input_player_frame* frame) {
	if(!container_menu_sort_enabled(menu, wc)) return;
	struct container_menu layout = *menu;
	container_menu_sort_layout(&layout, width, height, wc);
	if(!menu->sort_open) {
		struct gutil_button_bounds bounds;
		container_menu_sort_entry_bounds(&layout, wc, ox, oy, &bounds);
		int font = layout.sort_entry_font ? (int)layout.sort_entry_font : 16;
		int tw;
		if(layout.sort_entry_w > 0) {
			sort_bevel_plate(&bounds, menu->sort_focus);
			tw = layout.sort_entry_w - (font <= 14 ? 10 : 12);
		} else {
			tw = gutil_font_width("Sort", font);
		}
		int tx = bounds.x + (bounds.width - tw) / 2;
		int ty = bounds.y + (bounds.height - font) / 2;
		if(ty < bounds.y + 1) ty = bounds.y + 1;
		gutil_text_rgb(tx, ty, "Sort", font, false, GUTIL_INK_RGB);
		if(menu->sort_focus) gutil_menu_focus_border(&bounds);
		return;
	}
	struct sort_popup_layout L;
	sort_popup_layout(&layout, wc, ox, oy, width, height, frame, &L);
	if(L.locked) {
		/* Modal scrim over the pane, then kit light card cleanly above the
		 * locked container view without touching the bottom hint row or HUD. */
		gfx_blending(MODE_BLEND);
		gfx_texture(false);
		gutil_texquad_col(ox, oy, 0, 0, 0, 0, width, height, 0, 0, 0, 110);
		gfx_texture(true);
		gfx_blending(MODE_OFF);
		gutil_light_card(&(struct gutil_button_bounds){L.x, L.y, L.w, L.h});
		gfx_blending(MODE_BLEND);
	} else {
		container_chest_panel(L.x, L.y, L.w, L.h);
	}
	gutil_text_rgb(L.title_x, L.title_y, "Sort", L.font, false, GUTIL_INK_RGB);
	static const char* labels[] = {"Chest: group & stack", "Chest: stack only",
		"Inventory: group & stack", "Inventory: stack only"};
	for(unsigned k = L.first; k < 4u; k++) {
		struct gutil_button_bounds bounds = {L.x + 12,
			L.row_y + (int)(k - L.first) * L.row_h, L.w - 24, L.row_h};
		int ty = bounds.y + (L.row_h - L.font) / 2;
		gutil_text_rgb(bounds.x + 6, ty, labels[k], L.font, false, GUTIL_INK_RGB);
		if(menu->sort_operation == k) gutil_menu_focus_border(&bounds);
	}
	bool held = inventory_get_picked_item(windowc_get_latest(wc), NULL);
	bool busy = wc->sort.status == WINDOW_SORT_RUNNING || wc->sort.status == WINDOW_SORT_ADMISSION;
	char hint[96];
	if(held) snprintf(hint, sizeof(hint), "Place held stack first");
	else if(busy) snprintf(hint, sizeof(hint), "Sorting...");
	else if(menu->send_failed && menu->server_wait) snprintf(hint, sizeof(hint), "Waiting for server...");
	else if(menu->send_failed) snprintf(hint, sizeof(hint), "Action not sent. Try again.");
	else if(menu->sort_operation < 2) snprintf(hint, sizeof(hint), "All %u chest slots", (unsigned)wc->slot_count - 36);
	else snprintf(hint, sizeof(hint), "Hotbar stays put");
	bool blocked = held || busy || menu->send_failed;
	const struct menu_material* mat = menu_material_get();
	bool dark_card = mat->ink[0] > 128;
	if(blocked)
		gutil_text_rgb(L.title_x, L.hint_y, hint, L.font, false,
			dark_card ? 255 : 124, dark_card ? 160 : 37, dark_card ? 160 : 37);
	else
		gutil_text_rgb(L.title_x, L.hint_y, hint, L.font, false, GUTIL_INK_RGB);
	if(L.locked) {
		bool ptr = menu->pointer_available;
		bool hov_apply = ptr && gutil_button_hit(&L.apply, menu->pointer_x + (float)ox, menu->pointer_y + (float)oy);
		bool hov_back = ptr && gutil_button_hit(&L.back, menu->pointer_x + (float)ox, menu->pointer_y + (float)oy);
		sort_draw_action_button(&L.apply, frame, IB_GUI_CLICK, "Apply",
			L.font, L.glyph_size, held || busy, hov_apply);
		sort_draw_action_button(&L.back, frame, IB_INVENTORY, "Back",
			L.font, L.glyph_size, false, hov_back);
		return;
	}
	/* Legacy footer hints below the chest panel. */
	int cell = frame ? frame->glyphs[IB_GUI_CLICK] : -1;
	if((held || busy) && cell >= 0 && cell < INPUT_GLYPH_CELLS) {
		gutil_prompt_glyph_gray(L.apply.x, L.apply.y, 32, cell, 140);
		gutil_text_rgb(L.apply.x + 36, L.apply.y + 8, "Apply", 16, true, 160, 160, 160);
	} else gutil_menu_hint_owned(frame, L.apply.x, L.apply.y, IB_GUI_CLICK, "Apply");
	gutil_menu_hint_owned(frame, L.back.x, L.back.y, IB_INVENTORY, "Back");
}

int container_slot_extent(const struct container_menu* menu, const struct container_slot* slot) {
 return slot->extent ? slot->extent : menu->slot_extent ? menu->slot_extent : 16 * GFX_GUI_SCALE;
}
