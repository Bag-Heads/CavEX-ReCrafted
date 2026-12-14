/* Native container input/presentation. Server inventory rules live elsewhere. */
#ifndef CONTAINER_MENU_H
#define CONTAINER_MENU_H

#include <stddef.h>
#include <stdint.h>

#include "../../graphics/menu_focus.h"

/* Size pass (DESIGN-BUILD 11-22, plan R2.5): a menu helper with several call
 * sites stays ONE copy. At -O3 the compiler pasted each of these bodies into
 * every caller (the menu painters and steps call the same small helpers 3 to
 * 15 times). No behaviour: the same code runs, through a call. Menu code
 * only -- never put this on a hot world / mesher path. */
#define MENU_ONE_COPY __attribute__((noinline))

struct window_container;
struct client_session;

struct container_slot {
	int x, y; /* panel-relative physical pixels */
	size_t slot; /* authoritative window slot id */
	uint8_t extent; /* zero inherits the menu size */
};

/* Depth of the commit-cue ring below. Ordinary clicks are press edges, so at
 * most one transfer is issued per frame; four in flight covers the deepest
 * pipelining a player can reach inside the dispatcher's own 90 ms item-cue
 * repeat guard, which would collapse anything deeper into one audible cue
 * anyway. Overflow drops the OLDEST arm and counts it in item_cue_dropped. */
#define CONTAINER_MENU_CUE_PENDING 4

struct container_menu_cue {
	uint32_t serial;	 /* wc->rejection_serial the click was sent under */
	uint32_t generation; /* wc->generation the click was sent under */
	uint16_t action;	 /* that click's own window action id */
	uint8_t cue;		 /* enum menu_sound_event this transfer owes */
};

struct container_menu {
	int slot_extent; /* zero retains legacy 32px hit targets */
	struct client_session* sort_owner;
	bool sort_focus, sort_open, sort_compact;
	bool return_only; /* acknowledged cursor return without closing the window */
	bool sort_disabled; /* presenter has no Sort control */
	unsigned sort_operation;
	int sort_x, sort_y;
	/* Explicit Sort entry & popup placement for locked views (full/split chest
	 * in container_compact.c, full/split inventory in recipe_browser.c). When
	 * sort_entry_w == 0 / sort_panel_w == 0, legacy layout math applies. */
	int sort_entry_x, sort_entry_y, sort_entry_w, sort_entry_h;
	uint8_t sort_entry_font; /* 0 -> 16 px; split locked views use 14 px */
	int sort_panel_x, sort_panel_y, sort_panel_w, sort_panel_h;
	struct gutil_settle sort_settle;
	struct gutil_menu_focus focus;
	int selection_origin; /* enum gutil_menu_origin; keep gui_util out of this header */
	int pointer_hit; /* raw hovered slot index, even while the ring owns focus */
	struct gutil_menu_repeat repeat;
	size_t selected;
	bool pointer_available, pointer_on_slot, send_failed;
	bool close_requested, return_blocked, suspended;
	/* close_force: Close was pressed while the window was blocked (pending
	 * click/correction/ack), so it closes at once as Beta does
	 * (EntityClientPlayerMP.java:132-135). server_wait: the last refused
	 * action was refused because the server still owes a correction, not
	 * because a send failed ("Waiting for server..." label). */
	bool close_force, server_wait;
	uint32_t close_rejection_serial;
	/* Commit-timed transfer cues (sound-events.md: "Actual transfer/save
	 * success hooks must come from authoritative completed operations").
	 * A sent user transfer click that predicted a real mutation arms ONE ring
	 * entry carrying its own action id, the rejection serial AND the window
	 * generation it was sent under, plus which approved cue it owes:
	 * MENU_SOUND_ITEM for an ordinary transfer, MENU_SOUND_SELECT for the
	 * crafting RESULT slot, whose completed craft keeps the approved
	 * confirmation cue ("Keep the approved crafting cues and recipes
	 * unchanged", sound-events.md; "completed successful craft/sort",
	 * crafting-chests.md). container_menu_step plays each entry only once
	 * THAT action's authoritative accept lands.
	 *
	 * A RING, not a single slot: nothing gates ordinary (non quick-move)
	 * click pipelining, so a player can have several unacknowledged transfers
	 * in flight; a single arm was overwritten by the next click and the first
	 * accept then played nothing. Entries are armed and resolved strictly
	 * FIFO -- action ids increase and the server acks in order.
	 * Never a wire field, never presentation. */
	struct container_menu_cue item_cue[CONTAINER_MENU_CUE_PENDING];
	uint8_t item_cue_head, item_cue_count;
	/* Arms discarded because more than CONTAINER_MENU_CUE_PENDING transfers
	 * were in flight at once. Counted, never silently ignored. */
	uint16_t item_cue_dropped;
	/* One-frame flag: the sort panel's own Back control closed the panel, so
	 * the panel-change cue below is the Back cue, not the section cue
	 * ("Back on successful return/resume"; "A cancelled discard prompt uses
	 * Back ... opening it uses category"). */
	bool sort_back;
	unsigned return_steps;
	size_t section_selection[3];
	float pointer_x, pointer_y, pointer_angle;
	/* Q7 (maintainer 2026-10-31): the full-screen 90-slot chest shows ONE
	 * 27-slot half at a time, paged like the split chest. page_count > 1 makes
	 * the header's "<" ">" arrows pointer targets and turns Section L/R into
	 * a half swap of `page` (the owning screen refills its slots from it);
	 * page_count <= 1 (every other window) keeps Section L/R as the focus
	 * section jump and hit-tests NO header rect (the unpaged chest draws
	 * none). */
	unsigned page, page_count;
	/* UI card 02 (maintainer 2026-11-19, "one hotbar everywhere"): when
	 * live_count is nonzero, slots[live_first .. live_first + live_count) are
	 * the LIVE HUD hotbar cells (container_live_hotbar_slots): the panel
	 * draws nothing for them, the HUD does, and the D-pad follows the
	 * one-hotbar rule (container_menu_live_step). live_return is 1 + the
	 * index of the box slot the highlight last came down from (0 = none).
	 * All zero = every screen before card 02, unchanged. */
	size_t live_first, live_return;
	uint8_t live_count;
	/* DESIGN-BUILD 11-22 (r20 split containers): the live row is drawn
	 * INSIDE the Inventory box, under the bag (container_compact.h), not on
	 * the HUD under everything. Up/Down then stay in the column: a box cell
	 * counts as above/below only when its columns overlap the selected
	 * cell's (as Left/Right already stay on the row), so the bag's bottom
	 * row goes down to the hotbar row under it and never sideways into a
	 * lower cell of the box beside it. Everything else is the rule above.
	 * false = every screen before, unchanged. */
	bool live_in_box;
	/* UI card 02 round 2 -- the pointer rule's memory (see "THE POINTER RULE"
	 * below). What the pointer was on at the END of the previous step:
	 * settle_valid / settle_hit for slots (container_menu_step keeps them),
	 * settle_control_valid / settle_control for the screen's other controls
	 * (container_menu_control_press keeps them). All zero = "no pointer last
	 * frame". Read only by a menu with a live hotbar row. */
	bool settle_valid, settle_control_valid;
	int settle_hit, settle_control;
};

/* ---- UI card 02 round 2: THE POINTER RULE of a locked container ----------
 * (The maintainer's card 01 rule, applied to slots by the lead on Sol
 * R-UI02a P1-1.) It applies to every menu that has a live hotbar row
 * (live_count != 0) -- the dispenser now, every container that moves to the
 * locked look later -- and to nothing else: a menu with live_count == 0
 * keeps the shared activation rule (gutil_menu_activate_decide) unchanged.
 *
 * With the pointer ON SCREEN (pointer_valid in this pane):
 *   - Pick, Split and Quick move act ONLY on the slot the pointer has
 *     rested on for one full frame: it was on that same slot at the end of
 *     the previous frame, and this frame carries the fresh press edge. The
 *     highlight goes to that slot. The D-pad's highlight is never clicked
 *     while the pointer is on screen.
 *   - a press with the pointer on a hint cell, the Move legend, a tab, a
 *     box border or the dimmed world never clicks a slot;
 *   - the frame the pointer COMES BACK (valid now, not valid last frame)
 *     ignores the press, wherever the pointer lands.
 * The frame the pointer is LOST (valid last frame, not now) ignores the
 * press too. With the pointer off screen for a full frame or more, the
 * D-pad's highlight + the button act as before. A frame that also carries a
 * direction never clicks (R-B). Drop and Close are not slot clicks and are
 * not gated here.
 *
 * The screen's OTHER pointer targets (hint cells, tabs, arrows) follow the
 * same rule through container_menu_control_press: the caller says which of
 * its controls the pointer is on this frame (any id >= 0, or
 * CONTAINER_CONTROL_NONE) and gets that id back only when the pointer was
 * on the same control at the previous call and this frame's Pick is fresh,
 * with no direction held. Call it once per step, every step, before
 * container_menu_step. container_row_apply_locked then turns a pressed row
 * action into input: Close / Drop / Tab / page swap become that action;
 * the Pick / Split / Quick move cells are words for the pointer -- the
 * press is consumed and no slot is clicked (the buttons themselves still
 * work on the slot under the pointer). The pointer is consumed for the rest
 * of the frame either way. */
#define CONTAINER_CONTROL_NONE (-1)
struct container_input;
int container_menu_control_press(struct container_menu* menu,
	const struct container_input* input, int control);

/* ---- UI card 02: the live hotbar as the hotbar row ------------------------
 * FROZEN after card 02 (cards 13/14/15 call these; none of them edits
 * screen_ingame.c). Owner/pane: everything is pane-local -- pass the pane's
 * own width x height (640x480, or the owner's 640x240 half) and step/draw
 * with that owner's input, window and glyphs, as the compact views already do.
 *
 * container_live_hotbar_cell: HUD hotbar cell k (0..8) of a width x height
 * pane -- 20 GUI units square on the hotbar's own pitch, 1 unit inside the
 * bar (x 140 + 40 k, y 385 of 480 / 153 of 240 at 640 wide). The gameplay
 * selector frame is this rectangle grown by 2 units.
 * container_live_hotbar_slots: the 9 descriptors for a window whose hotbar
 * starts at wire slot `hotbar_base` -- the ACTIVE window's own ids
 * (inventory 36, workbench 37, furnace 30, dispenser 36, chest 54, large
 * chest 81): out[k] = {cell k, slot hotbar_base + k, extent 40}. The caller
 * appends them to its slot list and sets menu.live_first / live_count; the
 * pointer then hit-tests them like any slot and a click sends that wire slot.
 * container_menu_live_index: 0..8 when slots[index] is a live cell, else -1.
 * container_menu_live_step: the D-pad under the one-hotbar rule, used by
 * container_menu_focus_step whenever live_count is set:
 *   - inside the boxes: one cell per press; Left/Right only along the row
 *     (a facing box on the same row is crossed, nothing jumps diagonally);
 *     Up/Down to the nearest cell above/below, crossing boxes;
 *   - Down from a row with no box cell under it: the live cell with that
 *     cell's COLUMN NUMBER in its box row (clamped to 8);
 *   - on the live row: Left/Right one cell, Down stays, Up goes back to the
 *     box row it came from, at the live cell's column number (clamped to
 *     that row's width);
 *   - round 2 (Sol R-UI02a P2-2): Up from a live cell the D-pad did NOT walk
 *     down to -- the opening focus, or a cell the pointer chose (a pointer
 *     selection clears live_return) -- goes to the bag slot straight above
 *     it in Beta's slot order: wire slot (live cell's slot - 9), the same
 *     column of the last main row, in every window. If that slot is not on
 *     screen: the nearest box cell above.
 * Returns the new index; no wrap; never changes a wire slot. */
struct gutil_button_bounds container_live_hotbar_cell(int width, int height,
	int k);
void container_live_hotbar_slots(struct container_slot out[9], int width,
	int height, size_t hotbar_base);
int container_menu_live_index(const struct container_menu* menu, size_t index);
size_t container_menu_live_step(struct container_menu* menu,
	const struct container_slot* slots, size_t count, size_t selected,
	int direction);

/* Sort UI (Milestone 2 #66): enabled for single/large wooden chests (63/90)
 * and player main inventory (45). Hotbar, armor, crafting grid/output and
 * local minecart chests are excluded. */
bool container_menu_sort_supported(const struct window_container*);
bool container_menu_sort_enabled(const struct container_menu*,
	const struct window_container*);
void container_menu_sort_open_panel(struct container_menu*,
	const struct container_slot* slots, size_t count,
	const struct window_container*);
struct input_player_frame;
struct container_input;
void container_menu_sort_layout(struct container_menu*, int width, int height,
	const struct window_container*);
void container_menu_sort_render(const struct container_menu*, struct window_container*,
	int x, int y, int width, int height, const struct input_player_frame*);

struct gutil_button_bounds;
void container_menu_sort_entry_bounds(const struct container_menu*,
 const struct window_container*, int x, int y, struct gutil_button_bounds*);
void container_menu_sort_popup_bounds(const struct container_menu*,
	const struct window_container*, int ox, int oy, int width, int height,
	struct gutil_button_bounds* out);

/* Self-contained Inventory-Sort helpers for recipe_station (WINDOW_TYPE_INVENTORY,
 * full screen and split panes). `pane`: 0 = lower, 1 = upper.
 *   _station_layout: installs non-overlapping Sort entry & popup bounds inside
 *                    recipe_station's right box (L.right).
 *   _station_step:   call near the top of station_step; returns true when the
 *                    Sort popup or Sort button consumed this frame.
 *   _station_render: call right before drawing texture_pointer in
 *                    recipe_station_render. */
struct server_rpc;
typedef bool (*container_send_fn)(void* user, struct server_rpc* rpc);
void container_menu_sort_station_layout(struct container_menu*, int width,
	int height, unsigned pane, const struct window_container*);
bool container_menu_sort_station_step(struct container_menu*,
	struct client_session* owner, const struct container_slot* slots,
	size_t count, int width, int height, unsigned pane,
	struct window_container* wc, uint8_t window,
	const struct container_input* input, float dt,
	container_send_fn send, void* user, bool* slots_focus);
void container_menu_sort_station_render(const struct container_menu*,
	struct window_container*, int width, int height, unsigned pane,
	const struct input_player_frame*);
/* Frozen chest-only presentation; rect order: Prev, title, Next, Sort. */
void container_chest_panel(int x, int y, int width, int height);
void container_chest_header_rects(int x, int y, int width, const char* title,
	struct gutil_button_bounds* out);
/* Title, plus plain "<" ">" pointer arrows at rects 0/2 when `paged`. */
void container_chest_header_paged(int x, int y, int width, const char* title,
	bool paged, const struct input_player_frame*);
/* The full-screen chest's header title: "Chest" for the 63-slot window,
 * "Chest 1" / "Chest 2" for the paged 90-slot one (menu->page). The painter
 * and the pointer hit-test both use it, so the arrows sit where they are
 * drawn. */
const char* container_chest_title(const struct container_menu*,
	const struct window_container*);
/* Player 1's full-viewport container screens: draws `window`'s bottom row. */
void container_menu_row(uint8_t window);
void container_menu_arrow(const struct gutil_button_bounds* rect, const char* arrow);
void container_chest_slot(int x, int y);
/* `bag` 0: the full-screen white label column; > 0: the ink label centred in
 * a `bag` px tall column (the compact chest's info column). */
void container_chest_info(int x, int y, int width, int bag, const char* text);

int container_slot_extent(const struct container_menu*, const struct container_slot*);

struct window_container;
struct server_rpc;
struct input_player_frame;
/* One player's frame: directions are held; ordinary actions are press edges.
 * Pointer coordinates are local to that player's viewport;
 * the caller rejects pointers outside it before setting pointer_valid. */
struct container_input {
	bool suspended;
	bool up, down, left, right;
	bool close, pick, split, drop, page, previous, quick_move;
	bool page_pressed, page_held, page_released, page_swap, page_hold;
	unsigned page_held_ms; /* menu-only gesture; HOLD is not wired to Sort */
	bool pointer_valid;
	float pointer_x, pointer_y, pointer_angle;
};

void container_menu_read_input(struct container_input* input,
	int x, int y, int width, int height);
void container_menu_read_player(struct container_input* input,
	const struct input_player_frame* frame, int x, int y, int width, int height);
void container_menu_read_player_owned(struct container_input* input, unsigned player,
	const struct input_player_frame* frame, int x, int y, int width, int height);
bool container_menu_send(void* user, struct server_rpc* rpc);
/* Returns true only when a close request was sent. No global screen change. */
bool container_menu_step(struct container_menu* menu,
	const struct container_slot* slots, size_t count, int x, int y,
	struct window_container* wc, uint8_t window,
	const struct container_input* input, float dt,
	container_send_fn send, void* user);
void container_menu_focus_step(struct container_menu* menu,
	const struct container_slot* slots, size_t count, int x, int y,
	const struct container_input* input, float dt);
bool container_menu_section_step(struct container_menu* menu,
	const struct container_slot* slots, size_t count, size_t main_base,
	const struct container_input* input);
void container_menu_label(const struct container_menu* menu,
	struct window_container* wc, size_t slot, char* label, size_t capacity);

/* ---- The container hint row (controller UI redesign 2026-10-31, part B) ----
 * Every container screen shows its button prompts in ONE bottom-left row,
 * drawn by the shared gutil_hint_row helper (gui_util.h), never inside the
 * panel. The row is also a pointer target (WIRING-PLAN Q2): clicking a cell
 * performs that cell's action on the focused slot. The layout is resolved by
 * the same function for the painter and the pointer, so a hit rectangle is
 * exactly what is drawn. Frame = the whole viewport or one split pane. */
enum container_row_kind {
	CONTAINER_ROW_INVENTORY, /* Crafting / Pick / Split / Close (+ Drop) */
	CONTAINER_ROW_STORAGE,   /* Pick / Split / Quick Move / Section / Close (+ Drop) */
	CONTAINER_ROW_MACHINE,   /* Pick / Split / Quick Move / Close (+ Drop) */
	CONTAINER_ROW_MANUAL,    /* Pick / Split / Quick Move or Drop / Recipes */
};
enum container_row_action {
	CONTAINER_ROW_PICK, CONTAINER_ROW_SPLIT, CONTAINER_ROW_QUICK,
	CONTAINER_ROW_DROP, CONTAINER_ROW_CLOSE, CONTAINER_ROW_PAGE_SWAP,
	CONTAINER_ROW_SECTION,
	CONTAINER_ROW_MOVE, /* UI card 02: the D-pad legend; never an action */
};
#define CONTAINER_ROW_ITEMS 6
enum container_row_kind container_row_kind_for(const struct window_container* wc);
struct gutil_hint_row;
/* Lays the row out for `kind` (`held`: the cursor holds a stack; `paged`:
 * the Section L+R pair is shown). Fills `row` and, for each laid-out item
 * index, `actions[item]`. Returns the cell count. */
int container_row_layout(enum container_row_kind kind, bool held, bool paged,
	const struct input_player_frame* frame, int x, int y, int width, int height,
	struct gutil_hint_row* row, enum container_row_action actions[CONTAINER_ROW_ITEMS]);
void container_row_draw(enum container_row_kind kind, bool held, bool paged,
	const struct input_player_frame* frame, int x, int y, int width, int height);
/* A pointer press on a row cell becomes exactly that cell's action on the
 * focused slot (the pointer is consumed so no slot under it is clicked).
 * Returns the action taken, or -1 (input untouched). */
int container_row_click(enum container_row_kind kind, bool held, bool paged,
	const struct input_player_frame* frame, int x, int y, int width, int height,
	struct container_input* input);

/* UI card 02 -- the LOCKED container row (DESIGN-LOCK: Move legend shown,
 * Close always, max 5 hints full / 4 split, glyphs only here). OPT-IN: a
 * screen moves to it with its own card; the three functions above stay
 * byte-identical for the others. Differences from them: "Move" (the owner's
 * D-pad) is the first cell and a LEGEND (drawn, never hit); the row is laid
 * out by gutil_hint_row_layout_locked, centred, inside the pane's GAMEPLAY
 * hint strip (screen_ingame_row_band: rows 428..455 of 480, 196..223 of a
 * 240 pane), so it sits under the live hotbar exactly where the HUD row
 * was; the paged pair reads "Tab". The painter and the pointer use the same
 * layout, so a hit rectangle is exactly what is drawn. FROZEN after card 02. */
#define CONTAINER_ROW_LOCKED_ITEMS 8
int container_row_layout_locked(enum container_row_kind kind, bool held,
	bool paged, const struct input_player_frame* frame, int x, int y, int width,
	int height, struct gutil_hint_row* row,
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS]);
void container_row_draw_locked(enum container_row_kind kind, bool held,
	bool paged, const struct input_player_frame* frame, int x, int y, int width,
	int height);
/* Round 2: the drawn row as a pointer target. container_row_hit_locked is
 * the row item under (px, py) -- an index into `actions`, never the Move
 * legend -- or -1; pure, from the same layout the painter draws. The press
 * itself goes through container_menu_control_press (the pointer rule above)
 * and container_row_apply_locked. (Round 1's container_row_click_locked,
 * which acted on the press frame without the settle rule, is gone.) */
int container_row_hit_locked(enum container_row_kind kind, bool held,
	bool paged, const struct input_player_frame* frame, int x, int y, int width,
	int height, float px, float py,
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS]);
void container_row_apply_locked(enum container_row_action action,
	struct container_input* input);
/* DESIGN-BUILD 11-22 (r20 split containers): the SAME locked row -- items,
 * priorities, cap, legend -- laid out in the caller's `band` (absolute; the
 * strip's bottom edge is the band's, glyphs start 2 rows under its top)
 * instead of the pane's gameplay hint strip, and with the paged pair's word
 * given by the caller (`paged_label`, NULL = "Tab"; the Large Chest says
 * "Chest 1 / 2"). container_row_layout_locked is this with the gameplay
 * strip and "Tab". The painter draws the returned row (gutil_hint_row_draw)
 * and the pointer hit-tests it (gutil_hint_row_hit; a hit on
 * CONTAINER_ROW_MOVE is the legend, never an action). */
int container_row_layout_band(enum container_row_kind kind, bool held,
	bool paged, const char* paged_label, const struct input_player_frame* frame,
	struct gutil_button_bounds band, bool split, struct gutil_hint_row* row,
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS]);

// Directions: -1 up, +1 down, -2 left, +2 right. No wrap; empty slots count.
size_t container_menu_neighbor(const struct container_slot* slots, size_t count,
							   size_t selected, int direction);

/* READ-ONLY OBSERVATION (push-0921/B4b, Astra gate 1 Lane B item 3: "authorize
 * only the minimal observation seams"). Where DIRECTIONAL focus currently
 * sits, as a window-0 slot number -- main 9..35, hotbar 36..44, which is the
 * numbering the protocol and mc173-diag's receipts both use.
 *
 * Returns -1, meaning "not on one of the player's own 36 stacks", when:
 *   - the focus is on the craft output, a crafting slot or an armor slot
 *     (window slots 0..8): they are not the player's carried inventory and an
 *     inventory-move script must never treat one as its source or target;
 *   - the POINTER owns focus (gutil_menu_pointer_focus). `selected` is then
 *     the cursor's answer, not the directional one the caller is walking, and
 *     reporting it would let a script believe a keypress landed;
 *   - the menu is suspended, sorting or closing, or `selected` is out of
 *     range.
 *
 * Valid for the PLAYER-INVENTORY window. A chest's own slots use a different
 * numbering (its container first, then the player's 36), so a chest menu would
 * be answered in that window's numbers; screen_inventory.c is the only caller.
 * Observes only -- changes nothing, and nothing in the game branches on it. */
int container_menu_focus_player_slot(const struct container_menu* menu,
									 const struct container_slot* slots,
									 size_t count);
void container_menu_update(struct container_menu* menu,
	const struct container_slot* slots, size_t count, int x, int y,
	uint8_t window, float dt);
void container_menu_item_name(const struct container_menu* menu, uint8_t window,
	size_t slot, int width);

#endif
