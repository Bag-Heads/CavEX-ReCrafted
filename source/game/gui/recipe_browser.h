/* Copyright (c) 2026 CaveWii contributors. GPL-3.0-or-later. */
/* Native recipe guide (Console Workbench / Pocket Ledger).
 *
 * Presentation and navigation only: no recipe is executed here. Crafting goes
 * through the server-authoritative one-batch transaction (recipe_craft.h,
 * network/inventory_crafting.h); this module only names WHICH registration the
 * player selected and reports the reply reason back to the player.
 *
 * Design authority: docs/ui_design/approved/specs/crafting-chests.md and
 * specs/menus.md, with docs/ui_design/approved/menus.html as the visual
 * authority. The catalog below is the approved one: 145 reachable entries
 * representing 146 registrations (the two mushroom-stew arrangements share one
 * entry), across eight categories and 66 families, with the iron chest and the
 * four chainmail registrations deliberately excluded. */
#ifndef RECIPE_BROWSER_H
#define RECIPE_BROWSER_H

#include "container_menu.h"
#include "menu_header.h"
#include "portrait_look.h"
#include "../../item/item_types.h"
#include "../../network/recipe_craft.h"

struct inventory;
struct container_glyphs;

/* Approved catalog shape. These are hard counts, not upper bounds: the catalog
 * table is generated from the approved manifest for one exact recipe.c
 * (sha256 62171042...c9046b15) and tests/test_recipe_ui.c re-derives all three
 * from the live registry, so a registry change fails loudly instead of
 * silently dropping an entry out of reach. */
#define RECIPE_CATALOG_CATEGORIES 8
#define RECIPE_CATALOG_FAMILIES 66
#define RECIPE_CATALOG_ENTRIES 145
/* Registrations this build must hold for the catalog above to be complete.
 * Non-Beta BLOCK_IRON_CHEST recipe removed (maintainer 2026-12-12): 151 -> 150. */
#define RECIPE_CATALOG_REGISTRATIONS 150
/* Entries covered by the catalog, i.e. registrations minus the exclusions. */
#define RECIPE_CATALOG_REPRESENTED 146
#define RECIPE_CATALOG_NO_ALT RECIPE_CRAFT_INDEX_NONE

/* One reachable menu entry. `recipe` is the flat registry index in the
 * recipe_craft.h numbering -- exactly what the craft request carries.
 * `alternate` is the SECOND registration merged into this one entry (only the
 * stew pair uses it) or RECIPE_CATALOG_NO_ALT. The merged entry keeps its main
 * pattern still; Details alternates the two arrangements. */
struct recipe_catalog_entry {
	uint16_t recipe, alternate;
};
struct recipe_catalog_family {
	const char* name;
	uint16_t first, count;
};
struct recipe_catalog_category {
	const char* name;
	uint16_t first, count;
};

unsigned recipe_catalog_category_count(void);
const char* recipe_catalog_category_name(unsigned category);
unsigned recipe_catalog_family_count(unsigned category);
const char* recipe_catalog_family_name(unsigned category, unsigned family);
unsigned recipe_catalog_variant_count(unsigned category, unsigned family);
bool recipe_catalog_lookup(unsigned category, unsigned family, unsigned variant,
	struct recipe_catalog_entry* out);
/* True for a registration the approved availability policy keeps out of the
 * menu (iron chest, the four chainmail pieces). Never a claim about Beta. */
bool recipe_catalog_excluded(uint16_t recipe);

struct recipe_browser_entry {
	struct item_data result, cells[9];
	bool exact[9], shapeless;
	unsigned width, height;
};

struct recipe_browser_stock {
	struct item_data item;
	bool exact;
	unsigned need, have;
};

/* Resolved approved layout shared by drawing and pointer navigation. */
struct recipe_browser_geometry {
 int panel_y,footer_y,family_y,category_y;
 int panel_h,name_y; /* T13: panel height and the selected-name row */
 /* T13 fix r1: top y of the variant up/down chevrons (8 px tall) and the
  * family-row pointer band [band_top, band_bottom) they and the strip share.
  * Every row -- header, tabs, up chevron, strip, down chevron, name -- is
  * disjoint at every size, so each pointer target has exactly one owner. */
 int variant_up_y,variant_down_y,band_top,band_bottom;
 unsigned first,visible;
 int tile_x[7],cell_width[7];
};
/* Workbench (3x3) geometry; the frozen approved layout. */
void recipe_browser_geometry(int height,unsigned family,unsigned count,
 unsigned variant,unsigned variants,struct recipe_browser_geometry* out);
/* ui-build-1026/T13: the personal (2x2) guide is the Crafting PAGE of the
 * inventory, so it makes room for the "Inventory | Crafting" page header
 * (design-round-1026e v1-2 / v1-6): full panel 46..362 with the header above
 * it at y 24 (TV-safe, ci-1101/07), footer the bottom hint row; split panel
 * 8..192 with the header inside at 44,20
 * (to y 40), tabs 42..74, up chevron 76..84, strip 86..122, down chevron
 * 124..132, name 134..150, Have/Need 152, footer 184. grid 3 =
 * recipe_browser_geometry. */
void recipe_browser_geometry_grid(unsigned grid,int height,unsigned family,unsigned count,
 unsigned variant,unsigned variants,struct recipe_browser_geometry* out);
void recipe_browser_pattern_cells(const struct recipe_browser_entry* entry,unsigned grid,
 bool blocked,struct item_data out[9]);

/* ---- UI card 13: the crafting STATION (personal inventory + table) ------
 * One screen of two boxes (bC-astra-inv2x2-hb2.png, r13-table-*-hb2.png,
 * r12-split-*-hb2.png): the recipe box left -- a tab wheel over
 * RECIPE_STATION_PAGES pages, page 0 "Can make now" then the eight catalog
 * categories in catalog order, page dots, a grid of recipe cells -- and the
 * window box right: the REAL crafting grid + output (2x2 personal, 3x3
 * table; full screen only), armour + portrait (personal), the 27 bag slots.
 * The hotbar is the owner's LIVE HUD hotbar (card 02 frozen API), wire ids
 * main_base + 27 + k of the ACTIVE window (inventory 36.., workbench 37..).
 *
 * "Can make now" is a VIEW over the same catalog, not a ninth category: it
 * lists, in catalog order, exactly the entries whose
 * inventory_crafting_one_batch_preflight passes for this station NOW. The
 * verdicts are cached per owner (fixed arrays below) and rebuilt only when
 * the window's content signature changes (every slot incl. in-place server
 * updates, the held stack, pending/correction/transaction state, type and
 * size) -- never on an idle frame, never by the painter.
 *
 * r3 (R-UI13b C1): the rebuild is TIME-SLICED. A changed signature starts a
 * BACK build that runs at most RECIPE_STATION_SLICE preflights per step
 * (RECIPE_STATION_SLICE / CLIENT_LOCAL_PLAYERS in a split pane, so the two
 * split owners together never pass RECIPE_STATION_SLICE in one frame). The
 * shown list (cache_*) stays the last COMPLETE one; the back list is swapped
 * in whole when its sweep ends, and a new change restarts the sweep. The
 * cold list on open is sliced the same way: until the first sweep lands the
 * station shows "Checking recipes..." and Can make now is empty. A craft
 * always runs its own fresh preflight; the cache never sends.
 *
 * Presentation and navigation only: recipes, results, slot ids, window
 * clicks, held-stack return and the one-request craft path are unchanged.
 * Online (gstate.remote_session) one-press crafting drives the lockstep
 * per-click ACK sequencer (client_session_recipe_craft_request /
 * client_session_recipe_craft_step) over Beta 1.7.3 Packet102WindowClick +
 * Packet106Transaction with server-correction & partial-craft recovery; the
 * grid and the Manual Grid continue to work through ordinary window clicks. */
#define RECIPE_STATION_PAGES (1 + RECIPE_CATALOG_CATEGORIES)
#define RECIPE_STATION_CAN_MAKE 0
#define RECIPE_STATION_SLOTS 46 /* 4 armour + 9 grid + output + 27 bag + 9 live, at most */
#define RECIPE_STATION_TABS 5	/* tabs on screen: the active page centred */
#define RECIPE_STATION_NO_ENTRY 0xFF
#define RECIPE_STATION_VIEW_CELLS 30 /* full 5 x 6; split 6 x 2 */
#define RECIPE_STATION_NEEDS_MAX 5 /* r12 split needs strip: distinct ingredients shown (Beta max is 4, cake) */
/* r3 (R-UI13b C1): preflights per step, full screen. Chosen from the PC
 * cost (worst-case catalogue: 298 us / 145 preflights = 2.1 us each) times
 * the 20-50x Wii estimate (41-103 us each): 8 x 103 us = 0.82 ms, inside the
 * ~1 ms per-frame budget. A split pane gets 8 / CLIENT_LOCAL_PLAYERS = 4, so
 * both owners share the one frame budget. A full sweep lands in
 * ceil(145 / 8) = 19 steps (full) or 37 steps (split pane). The Wii timing
 * is OWED (estimate, not a measurement). */
#define RECIPE_STATION_SLICE 8
/* What the painter shows, built by the STEP only when one of its inputs
 * changes (r2, R-UI13a M2): the visible recipe results, the highlighted
 * entry, its ingredient rows (Details / split needs strip) with their
 * formatted counts, the fitted name and the status line with their x. An
 * idle frame neither scans stock nor formats a string; the painter only
 * reads this. */
struct recipe_station_view {
	uint32_t key;
	bool built, entry_valid, grid_empty, preview_fits, label_missing;
	struct recipe_browser_entry entry;
	struct item_data cells[RECIPE_STATION_VIEW_CELLS];
	struct item_data preview[9];
	uint8_t stock_count;
	struct {
		struct item_data item;
		bool missing;
		uint8_t need; /* SPLITINV-R12: the count the needs strip shows */
		int16_t qty_x;
		char name[40];
		char qty[12];
	} stock[9];
	int16_t name_x, label_x;
	char name[48];
	char label[96];
};
struct recipe_station {
	bool open;
	uint8_t window;		/* the owner's client window index */
	uint8_t page;		/* 0 = Can make now, 1 + k = catalog category k */
	uint8_t cell;		/* index into list[] (the ONE recipe highlight) */
	uint8_t scroll;		/* first visible row of the grid */
	uint8_t list_count;
	uint8_t list[RECIPE_CATALOG_ENTRIES]; /* catalog entry indices of the page */
	/* "Can make now" cache (fixed storage, no heap). */
	bool cache_valid;
	uint32_t cache_signature;
	uint32_t cache_builds; /* rebuilds since open (tests, cost telemetry) */
	uint8_t cache_reason[RECIPE_CATALOG_ENTRIES]; /* enum recipe_craft_reason */
	uint8_t can_count;
	uint8_t can[RECIPE_CATALOG_ENTRIES];
	/* r3 (C1): the BACK build, swapped into the cache_* list above only when
	 * complete. back_signature is the content it is sweeping; back_next the
	 * next catalog entry to preflight. */
	bool back_active;
	uint8_t back_next;
	uint8_t back_can_count;
	uint32_t back_signature;
	uint32_t back_starts;	 /* sweeps started since open (tests, telemetry) */
	uint16_t step_preflights; /* preflights run by the last refresh (tests) */
	uint8_t back_reason[RECIPE_CATALOG_ENTRIES];
	uint8_t back_can[RECIPE_CATALOG_ENTRIES];
	/* Focus: the recipe box or the window's slots (container menu below). */
	bool slots_focus;
	/* SPLITINV-MATCH: a split personal inventory opens on the first recipe
	 * of "Can make" (r20-fable-inventory-split.png). The list is swept in
	 * slices, so the highlight starts on the held hotbar slot and takes the
	 * first recipe when the first sweep lands with something to make --
	 * unless the player pressed anything first or moved the IR pointer.
	 * Cleared by that sweep, by any press and by a pointer move. */
	bool open_auto;
	bool open_pointer;		/* ... a pointer position was seen since open */
	float open_px, open_py; /* ... and where: a pointer that MOVES is a press */
	bool live_from_recipes; /* the live row was entered from the recipe box */
	bool online;
	int16_t width, height;	/* the pane */
	uint8_t pane;			/* r2: RECIPE_STATION_PANE_* (split only) */
	uint16_t main_base;
	struct gutil_settle settle;		/* recipe-box pointer targets */
	/* r2 (R-UI13a H2): WHAT the settled target was -- the recipe under a
	 * cell, the page under a tab, the action (+ highlighted recipe for
	 * Craft / Details) under a hint cell. A rebuild or scroll that puts
	 * something else under the same screen spot re-arms the rule. */
	uint32_t settle_key;
	struct recipe_station_view view;
	uint32_t view_builds; /* tests / cost telemetry */
	struct gutil_menu_repeat repeat; /* recipe-box D-pad */
	struct gutil_menu_focus focus;	 /* pointer vs D-pad ownership */
	bool pointer_valid;
	float pointer_x, pointer_y, pointer_angle;
	struct container_menu menu;
	struct container_slot slots[RECIPE_STATION_SLOTS];
	uint8_t slot_count;
};

/* One instance per player; selection never depends on ingredient availability.
 * Every field is a fixed-size struct member: the guide allocates nothing, per
 * frame or otherwise. */
struct recipe_browser {
 char close_status[64]; /* Owner host: recoverable held-stack close status. */
	struct gutil_menu_focus focus;
	int footer_selected;
	int footer_origin; /* enum gutil_menu_origin */
	struct gutil_menu_repeat repeat;
	/* Remembered selection: the family per category, the variant per family. */
	uint8_t category;
	uint8_t family[RECIPE_CATALOG_CATEGORIES];
	uint8_t variant[RECIPE_CATALOG_FAMILIES];
	uint8_t grid;			/* 2 = Pocket Ledger / personal, 3 = workbench */
	uint8_t detail_page;
	uint8_t detail_shape;	/* which merged arrangement Details is showing */
	float detail_timer;
	bool active, details, suspended, blocked;
	bool reduced_motion;	/* honours gui.reduced_motion: no stew alternation */
	/* One craft request in flight for THIS window. Input that could change the
	 * selection or start a second craft is locked while it is set. */
	bool pending;
	bool close_after_craft;
	uint32_t pending_serial;
	enum recipe_craft_reason reason;
	bool has_reason;
	bool availability_busy;
	enum recipe_craft_reason availability_reason;
	uint16_t availability_index;
	float pointer_x, pointer_y;
	struct recipe_station station; /* UI card 13 */
};

/* Decode one registration (flat recipe_craft.h index) into a preview. */
bool recipe_browser_entry_at(uint16_t recipe, struct recipe_browser_entry* out);
/* The selected entry's preview. `arrangement` picks between a merged entry's
 * two registrations (0 = main, 1 = alternate); a plain entry ignores it. */
bool recipe_browser_selected(const struct recipe_browser* browser,
	unsigned arrangement, struct recipe_browser_entry* out);
/* The flat index the craft request must carry for the current selection. */
uint16_t recipe_browser_selected_index(const struct recipe_browser* browser);

void recipe_browser_name(struct item_data item, bool exact, char* name, size_t capacity);
bool recipe_browser_fits(const struct recipe_browser_entry* entry, unsigned grid);
/* Only ordinary inventory/hotbar slots count. Exact metadata is reserved before
 * wildcards, so a single stack cannot satisfy two incompatible requirements.
 * Read-only accounting of the AUTHORITATIVE inventory -- never a prediction,
 * so Have/Need is correct again the moment the server's slot updates land. */
size_t recipe_browser_stock(const struct recipe_browser_entry* entry,
	const struct inventory* inventory, size_t main_base,
	struct recipe_browser_stock stock[9]);
/* `grid` is 3 for the Console Workbench and 2 for the personal Pocket Ledger.
 * `compact` selects the 640x240 split composition. */
void recipe_browser_open(struct recipe_browser* browser, unsigned grid);
void recipe_browser_refresh_availability(struct recipe_browser*,struct window_container*, bool session_busy);

enum recipe_browser_action {
	RECIPE_BROWSER_NONE,
	/* A: craft exactly one batch of the selected entry through the
	 * server-authoritative transaction. Never emitted while pending, and never
	 * for an entry that does not fit this station's grid. */
	RECIPE_BROWSER_CRAFT,
	RECIPE_BROWSER_MANUAL,
	RECIPE_BROWSER_CLOSE,
};
/* No RPC and no slot write happen here; the caller owns both. */
/* Explicit owner glyphs keep pointer footer hit widths aligned with rendering. */
enum recipe_browser_action recipe_browser_step_owned(struct recipe_browser*,
 const struct container_input*,const struct container_glyphs*,int width,int height,float dt);
enum recipe_browser_action recipe_browser_step(struct recipe_browser* browser,
	const struct container_input* input, int width, int height, float dt);
/* Does `input`'s pointer press hit the personal Crafting page's "Inventory"
 * row cell (the page swap back)? Pure; the caller ORs it into its page_swap
 * test, which runs before the step (Sol review 10-31 item 2). */
bool recipe_browser_row_page_swap(const struct recipe_browser*,
	const struct container_glyphs*, const struct container_input*, int width, int height);
/* Install the terminal reply for the in-flight craft. Clears pending; keeps the
 * reason for the silent rejection line. */
void recipe_browser_craft_reply(struct recipe_browser* browser,
	enum recipe_craft_reason reason);
void recipe_browser_render(const struct recipe_browser* browser,
	const struct inventory* inventory, size_t main_base,
	int x, int y, int width, int height, const struct container_glyphs* glyphs);

/* ---- UI card 13: the station API --------------------------------------
 * Pane-local layout (640x480 full, or the owner's 640x240 half), the ONE
 * description the painter and the pointer both use. Full screen: boxes end
 * above the HUD survival band (hearts block y 345) and nothing of the
 * station touches the live HUD hotbar. Split (SPLITINV-R12, maintainer
 * 2026-11-22): the ORIGINAL r12-split picture -- split menus hide the
 * pane's hearts and HUD hotbar (ruling 2026-11-20 late), so the boxes use
 * the pane down to row 177 and the hotbar is the 4th row INSIDE the window
 * box (the same 9 wire slots, still the menu's live row); hint row under
 * the boxes. Split has no on-screen crafting grid (the Manual Grid is its
 * route, as today). */
#define RECIPE_STATION_SPLIT_R12 1
/* SPLITINV-R12 r2 (lead ruling from DESIGN-LOCK line 6, each split half
 * keeps its own margins, safe y >= 24): the UPPER pane (player 1's, its top
 * is the TV's top edge) draws the whole r12 layout RECIPE_STATION_UPPER_DY
 * rows lower, so the raised open tab starts on row 24; the lower pane (its
 * top is the divider) is r12 as drawn. Full screen ignores the pane. */
#define RECIPE_STATION_PANE_LOWER 0u
#define RECIPE_STATION_PANE_UPPER 1u
#define RECIPE_STATION_UPPER_DY 18 /* the r12 value; kept for its tests' history */
/* DESIGN-BUILD 11-22 (maintainer ruling: the 11-20 r20 picks win;
 * r20-fable-inventory-split / -crafting-split, numbers from
 * render_r20_fable.py craft_split): a split pane's station is laid out from
 * the pane's first safe row b -- 12 in the LOWER pane, 24 in the UPPER one
 * (RECIPE_STATION_R20_UPPER_DY rows lower) -- in the 640 design frame:
 * tab wheel on its rail (open tab from row b+4), recipe box
 * {32,b+38,249,130} with 6 x 3 recipes on 25 px cells from (40,b+46), the
 * needs column at x 198 (what it eats on the top row, an arrow and what you
 * get on the second), page dots ending at x 271 on row b+106, the name well
 * {40,b+127,233,30}; window box {289,b+10,319,158}: title 14 px at
 * (333,b+15), the armour column (4 x 30 px, x 296 from b+30, the boots 4
 * rows lower; the crafting table shows the same four cells, display only),
 * the bag 9 x 3 on 30 px from (331,b+30) and the box's OWN hotbar row at
 * b+124 (the same 9 wire slots, the menu's live row). Hint row glyphs on
 * rows b+178 .. b+201. Supersedes the r12 split numbers above. */
#define RECIPE_STATION_R20_UPPER_DY 12
struct recipe_station_layout {
	bool full;
	struct menu_rect left, right;			/* the two light boxes */
	struct menu_rect tabs;					/* the tab wheel's strip */
	struct menu_rect title_left, title_right; /* full: title strips */
	int title_size;							 /* full 16, split 14 */
	int cols, rows, cell, grid_x, grid_y;	 /* recipe cells */
	int name_x, name_y, name_w;				 /* the selected item's name */
	bool name_centre;
	int dots_right, dots_y;					 /* page dots end x, top y */
	int armour_x, armour_y, armour_cell;	 /* personal only */
	int portrait_x, portrait_y, portrait_w, portrait_h; /* full personal */
	int label_x, label_y;					 /* "Crafting" over the 2x2 */
	int input_x, input_y, input_cell;		 /* real grid (full); -1 split */
	int output_x, output_y, output_cell;
	int arrow_x, arrow_y;
	int needs_x, needs_y;					 /* split: needs strip */
	int bag_x, bag_y, bag_cell;
	int bag_title_x, bag_title_y;			 /* -1: no title (r12 split has none) */
	/* SPLITINV-R12 (split only; full screen: rail.w 0, hotbar_x -1,
	 * row.w 0, armour_gap 0, needs_cell 0, name_size 16, tab_w 32). */
	struct menu_rect rail;					 /* the metal rail behind the tabs */
	int tab_w;								 /* tab width */
	int name_size;							 /* recipe name font */
	int needs_cell;							 /* needs-strip slot size */
	int armour_gap;							 /* extra rows before the boots */
	int hotbar_x, hotbar_y, hotbar_cell;	 /* the in-box hotbar row */
	struct menu_rect row;					 /* the hint row's band */
	/* r2: the tab chevrons' ONE rect each (drawn = hit); w 0 = the strip's
	 * own arrows (full screen) */
	struct menu_rect prev_arrow, next_arrow;
	/* r20 split: the inset well the selected recipe's name stands in
	 * (w 0 full screen) */
	struct menu_rect name_well;
};
/* DESIGN-GAPS-2: where a full-screen title strip's words start, from the
 * strip's top-left corner (the lock pictures' two_box). */
#define RECIPE_STATION_FULL_TITLE_DX 8
#define RECIPE_STATION_FULL_TITLE_DY 7
/* The ground of the full-screen inventory's portrait well (grey level). */
#define RECIPE_STATION_PORTRAIT_GROUND 24
void recipe_station_layout(unsigned grid, int width, int height,
	struct recipe_station_layout* out);
/* r2: the same with the pane (RECIPE_STATION_PANE_*); recipe_station_layout
 * is the lower pane. */
void recipe_station_layout_pane(unsigned grid, int width, int height,
	unsigned pane, struct recipe_station_layout* out);
/* The page shown on visible tab k (0..RECIPE_STATION_TABS-1); the active
 * page is the middle tab and the wheel wraps. */
unsigned recipe_station_tab_page(unsigned page, unsigned k);
struct menu_tab_strip;
bool recipe_station_tab_strip(const struct recipe_station_layout* layout,
	unsigned page, struct menu_tab_strip* out);
/* Open on `window` (`wc` its container, `hotbar` the held slot 0..8): fills
 * the slot descriptors (+ the 9 live cells), opens on "Can make now".
 * Personal: focus on the held live slot; table: on the first recipe. */
bool recipe_station_open(struct recipe_browser* browser, uint8_t window,
	struct window_container* wc, unsigned hotbar, int width, int height);
/* r2: open in a given split pane (RECIPE_STATION_PANE_*); _open = lower. */
bool recipe_station_open_pane(struct recipe_browser* browser, uint8_t window,
	struct window_container* wc, unsigned hotbar, int width, int height,
	unsigned pane);
/* Advance the "Can make now" verdicts by ONE slice (r3, C1): when the
 * window's content signature differs from the shown list, run at most this
 * pane's slice of preflights into the back list (restarting it when the
 * signature moved on); swap it in when the sweep is complete. Returns true
 * on the step that swapped a new list in. Called once per step; exposed for
 * tests and the cost probe. */
bool recipe_station_refresh(struct recipe_browser* browser,
	struct window_container* wc);
uint32_t recipe_station_signature(struct window_container* wc);
/* The catalog entry under the recipe highlight, or RECIPE_STATION_NO_ENTRY;
 * its registration is what the preview shows, what the name says and what
 * A requests. */
unsigned recipe_station_entry(const struct recipe_browser* browser);
uint16_t recipe_station_recipe(const struct recipe_browser* browser);
void recipe_station_set_page(struct recipe_browser* browser, unsigned page);
/* Put the recipe highlight on list cell `cell` (clamped; scrolls; keeps the
 * catalog selection on the same registration). */
void recipe_station_select(struct recipe_browser* browser, unsigned cell);
enum recipe_station_result {
	RECIPE_STATION_NONE,
	RECIPE_STATION_CLOSED, /* the window close finished (held stack returned) */
	RECIPE_STATION_MANUAL, /* open the Manual Grid (the caller owns it) */
};
struct client_session;
enum recipe_station_result recipe_station_step(struct recipe_browser* browser,
	struct client_session* owner, unsigned player, struct window_container* wc,
	const struct container_input* input, const struct container_glyphs* glyphs,
	float dt, container_send_fn send, void* user);
void recipe_station_render(const struct recipe_browser* browser,
	const struct client_session* owner, struct window_container* wc,
	const struct container_glyphs* glyphs);
/* PARITY-HANDSON: the personal station's figure look in the box x,y,w,h:
 * Beta's GuiInventory math (portrait_look.h) at the pointer while it owns
 * the focus, else at the focused slot's centre, else straight ahead. */
struct portrait_look recipe_station_portrait_look(const struct recipe_station* s,
	int x, int y, int w, int h);
/* Measurement seam (tests): the hint row exactly as the step and the
 * painter lay it out; acts[cell.item] is one of RECIPE_STATION_ACT_*. */
#define RECIPE_STATION_ACT_MOVE 0
#define RECIPE_STATION_ACT_CRAFT 1
#define RECIPE_STATION_ACT_CLOSE 4
#define RECIPE_STATION_ACT_MANUAL 10 /* split only: "Manual grid" (Quick Move) */
/* GC-X-MANUAL-CRAFTING (2026-11-26 "B"): full screen, Quick Move on the
 * recipe box focuses the first real crafting-grid slot on screen (2x2 / 3x3)
 * instead of opening the Manual Grid popup; leaves Details. False (nothing
 * changed) when no grid slot is laid out, as in a split pane. */
bool recipe_station_focus_grid(struct recipe_browser* browser);
struct input_player_frame;
struct gutil_hint_row;
int recipe_station_row_probe(const struct recipe_browser* browser,
	const struct input_player_frame* frame, bool held, struct gutil_hint_row* row,
	uint8_t acts[8]);
/* Observers for the walker: 1 = the recipe box has the focus. */
bool recipe_station_recipes_focused(const struct recipe_browser* browser);

void recipe_ui_chevron(int x,int y,int dx,int dy,bool enabled);
void recipe_ui_panel(int x,int y,int width,int height);

#endif
