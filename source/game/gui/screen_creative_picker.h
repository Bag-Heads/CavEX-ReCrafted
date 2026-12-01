/* Owner-local creative picker presentation. GPL-3.0-or-later. */
#ifndef SCREEN_CREATIVE_PICKER_H
#define SCREEN_CREATIVE_PICKER_H
#include "container_compact.h"
#include "container_menu.h"
#include "creative_picker_list.h"
#include "portrait_look.h"
struct input_player_frame;
struct client_session;

/* UI card 14 (r11-creative{,-inv}-wii-hb2.png, r15-{blocks,inv}-*-hb2.png):
 * ONE box with seven tabs -- the six catalogue groups and the player's own
 * inventory -- over the owner's LIVE HUD hotbar, which is the hotbar row of
 * every tab (card 02 frozen API). The box draws no hotbar row.
 *   group tabs  a 9-wide scrolling grid (5 rows full, 3 in a split pane).
 *               A = Take: ONE fire-and-forget SRPC_CREATIVE_GIVE per press.
 *               A on a live hotbar cell does nothing here (only catalogue
 *               cells grant).
 *   Inventory   the REAL window 0 through container_menu_step: the same
 *               slot ids, window clicks, held stack and close as card 13.
 * -/+ change the tab, one per press. Every pointer target follows the
 * settled-pointer rule (gutil_settled_activate; slots: the container's own).
 * Creative is local only: creative_picker_access() is checked at every
 * entry and again at every Take.
 *
 * DESIGN-BUILD 11-22 (maintainer Q3 ruling: r21 creative B without the chest
 * tab, r24-creative-inv/out/opt-notab.png) -- a SPLIT pane is two boxes:
 *   left   the catalogue: six tabs (no Inventory tab), 9 x 3 on 28 px cells,
 *          shown a PAGE (3 rows) at a time, and a name strip under it (the
 *          entry's name, "page of pages" right).
 *          A = Take (hotbar first), Quick move = To inventory (bag first).
 *   right  "Inventory": the REAL window 0 -- the armour column (wire 5..8,
 *          boots level with the hotbar row), the bag (9..35) and the box's
 *          OWN hotbar row (36..44, still the menu's live row); Pick, Split,
 *          Quick move, the held stack and Close as in the split chest.
 * D-pad Right from the list's last column crosses to the armour cell on
 * that row; Left from the armour column crosses back. Laid out from the
 * pane's first safe row b (24 upper pane, 12 lower), in the 640 design
 * frame. No HUD hotbar is drawn. Full screen is unchanged (seven tabs). */
#define CREATIVE_PICKER_TAB_INVENTORY CREATIVE_GROUP_COUNT
#define CREATIVE_PICKER_TABS (CREATIVE_GROUP_COUNT + 1)
#define CREATIVE_PICKER_COLS 9
#define CREATIVE_PICKER_ROWS_FULL 5
#define CREATIVE_PICKER_ROWS_SPLIT 3
#define CREATIVE_PICKER_CELLS (CREATIVE_PICKER_COLS * CREATIVE_PICKER_ROWS_FULL)
/* Inventory tab: 4 armour + 4 craft + output + 27 bag + 9 live. */
#define CREATIVE_PICKER_SLOTS 45

/* What the pointer rule and the tests call a target. */
enum creative_picker_target {
	CREATIVE_PICKER_T_NONE = -1,
	CREATIVE_PICKER_T_CELL = 0,	  /* + visible cell 0..44 */
	CREATIVE_PICKER_T_LIVE = 64,  /* + live hotbar cell 0..8 */
	CREATIVE_PICKER_T_TAB = 80,	  /* + tab 0..6 */
	CREATIVE_PICKER_T_ROW = 96,	  /* + hint row item */
};

struct creative_picker {
	const struct client_session* owner; /* whose window 0 and HUD hotbar */
	uint8_t player;
	bool compact, suspended, pointer_available, glyphs_valid;
	bool inventory_used; /* the Inventory tab stepped window 0 at least once */
	uint8_t tab;		 /* 0..5 a group, CREATIVE_PICKER_TAB_INVENTORY (full screen only) */
	int8_t live;		 /* full, group tabs: the live hotbar cell with the focus, -1 = the grid */
	/* split (two boxes): which pane half (CREATIVE_PICKER_PANE_*), whether
	 * the highlight is in the Inventory box (menu.selected) or on the list,
	 * and the group tab to show again after a full-screen Inventory tab. */
	uint8_t pane, last_group;
	bool side;
	uint8_t scroll[CREATIVE_GROUP_COUNT]; /* first visible row */
	uint16_t sel[CREATIVE_GROUP_COUNT];	  /* focused in-group entry */
	uint16_t count[CREATIVE_GROUP_COUNT]; /* entries per group (counted at open) */
	int width, height;
	float pointer_x, pointer_y, pointer_angle;
	struct gutil_menu_focus focus;
	struct gutil_menu_repeat repeat;
	/* The settled-pointer rule for cells, live cells (group tabs), tabs and
	 * hint cells; settle_what is WHAT was under the rested target (the
	 * catalogue index of a cell), so a scroll under a resting pointer
	 * re-arms it. */
	struct gutil_settle settle;
	int settle_what;
	struct container_glyphs glyphs; /* the owner's, from the last step */
	/* Inventory tab. */
	struct container_menu menu;
	struct container_slot slots[CREATIVE_PICKER_SLOTS];
	uint8_t slot_count;
	/* The visible page, refilled only when (tab, scroll, layout) changes. */
	uint32_t view_key;
	uint8_t view_count;
	struct item_data view[CREATIVE_PICKER_CELLS];
	uint16_t view_index[CREATIVE_PICKER_CELLS]; /* catalogue index */
	/* The focused item's name, formatted only when it changes. */
	uint32_t name_key;
	char name[2][32]; /* [0] the name; split: [1] the strip's right text */
	int16_t name_w;	  /* full: width of the name; split: of the right text */
	/* WALKER-CREATIVE: the picker's own count of Takes it SENT (one
	 * SRPC_CREATIVE_GIVE each) and the last one's item id; read by the
	 * menus_dwell walker through screen_creative_picker_walk_view. */
	uint32_t takes;
	uint16_t take_id;
};
enum creative_picker_action { CREATIVE_PICKER_KEEP, CREATIVE_PICKER_CLOSE };

/* Creative is CavEX-local only (maintainer exception 2026-08-25, scope
 * 2026-11-01): the world's creative flag AND no remote session. */
bool creative_picker_access(void);
/* `owner` may be NULL (no inventory window: the Inventory tab / box is not
 * offered). A split pane: player 0 (the host) is the UPPER pane, as the
 * other split menus; creative_picker_open_pane names the half. */
#define CREATIVE_PICKER_PANE_LOWER 0u
#define CREATIVE_PICKER_PANE_UPPER 1u
void creative_picker_open(struct creative_picker*, const struct client_session* owner,
	unsigned player, int width, int height);
void creative_picker_open_pane(struct creative_picker*, const struct client_session* owner,
	unsigned player, int width, int height, unsigned pane);
/* `frame` is the owner's; (x, y, width, height) its pane. */
enum creative_picker_action creative_picker_update(struct creative_picker*,
	const struct input_player_frame*, int x, int y, int width, int height,
	float dt, container_send_fn, void*);
/* Controller loss on a frame the caller does not step the picker (the
 * host's recovery gate): forget the pointer rule, latch input. */
void creative_picker_suspend(struct creative_picker*);
void creative_picker_render(struct creative_picker*, unsigned player, int width, int height);
/* PARITY-HANDSON: the Inventory tab figure's look in its well x,y,w,h. */
struct portrait_look creative_picker_portrait_look(const struct creative_picker*,
	int x, int y, int w, int h);
void screen_creative_picker_to_compact(struct creative_picker*);

/* WALKER-CREATIVE (menus_dwell's Creative leg, menu_autopilot.c): what the
 * FULL-SCREEN picker (screen_creative_picker, single player) shows, read
 * only -- no state changes, no sounds. false (every int -1, counts 0) when
 * that screen is not player 1's current screen.
 *   tab / tabs        the open tab and how many there are (the Inventory
 *                     tab is the last when window 0 exists);
 *   cell / item       group tabs: the highlighted catalogue entry (index in
 *                     its group) and its item id; -1 / 0 when the highlight
 *                     is on a live hotbar cell or the group is empty;
 *   slot              Inventory tab: the focused WIRE slot (armour 5..8),
 *                     slot_x/y/w its cell; armour_x/y/w/h the armour column;
 *   takes / take_id   the picker's own Take count and the last Take's id;
 *   free_slots        empty hotbar + bag slots of window 0 (-1 no window);
 *   item_slots        hotbar + bag slots holding `item`;
 *   take_slots        hotbar + bag slots holding `take_id`. */
struct creative_picker_walk_view {
	int tab, tabs, cell, item;
	int slot, slot_x, slot_y, slot_w;
	int armour_x, armour_y, armour_w, armour_h;
	unsigned takes;
	int take_id;
	int free_slots, item_slots, take_slots;
};
bool screen_creative_picker_walk_view(struct creative_picker_walk_view* out);
void screen_creative_picker_from_compact(const struct creative_picker*);

/* ---- geometry: ONE layout for the painter, the pointer and the tests ----- */
/* Same four ints as gutil_button_bounds (gui_util.h stays out of this
 * header: client_session.h includes it). */
struct creative_picker_rect { int x, y, width, height; };
struct creative_picker_layout {
	struct creative_picker_rect box;   /* full: the box; split: the catalogue box */
	struct creative_picker_rect tabs[CREATIVE_PICKER_TABS]; /* split: [TAB_INVENTORY] is empty */
	struct creative_picker_rect strip; /* full: title strip; split: the name strip */
	struct creative_picker_rect scrollbar; /* split: none (width 0) */
	int grid_x, grid_y, cell, rows;
	int name_x, name_y; /* split: the name in the strip; full: unused (right of strip) */
	/* split only (width 0 / -1 full screen): the Inventory box, its title,
	 * its own hotbar row, the hint row's band, and how much lower the 4th
	 * armour cell sits (level with the hotbar row) */
	struct creative_picker_rect inv_box, band;
	int title_x, title_y;
	int hotbar_x, hotbar_y, armour_gap;
	/* Inventory tab */
	int armour_x, armour_y, armour_cell;
	int craft_x, craft_y, craft_cell; /* full only (craft_cell 0 in a split pane) */
	int output_x, output_y;
	struct creative_picker_rect arrow, well;
	int craft_title_x, craft_title_y;
	int bag_x, bag_y, bag_cell;
};
void creative_picker_layout(int width, int height, unsigned active_tab,
	struct creative_picker_layout* out); /* a split pane: the LOWER half */
void creative_picker_layout_pane(int width, int height, unsigned active_tab,
	unsigned pane, struct creative_picker_layout* out);
/* The target under a pane-local point (enum creative_picker_target + index),
 * or CREATIVE_PICKER_T_NONE. Group tabs only know cells WITH an entry. */
int creative_picker_target_at(const struct creative_picker*, float px, float py);
/* The ONE highlight as a target: a cell, a live cell, or (Inventory tab;
 * split: the Inventory box) -1 with *slot = the focused slot descriptor index. */
int creative_picker_highlight(const struct creative_picker*, int* slot);
/* The drawn hint row (the same layout the pointer hit-tests); returns cells.
 * acts[item]: 0 Move (legend), 1 Take, 2 Pick, 3 Split, 4 Tab, 5 Close,
 * 6 To inventory, 7 Quick move (split). */
struct gutil_hint_row;
int creative_picker_row(const struct creative_picker*, struct gutil_hint_row* row,
	uint8_t acts[8]);
#endif
