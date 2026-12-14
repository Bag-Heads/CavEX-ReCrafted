/* Viewport-local manual containers. No global player, window or cursor owner. */
#ifndef CONTAINER_COMPACT_H
#define CONTAINER_COMPACT_H

#include "../../item/window_container.h"
#include "container_menu.h"

enum container_layout_mode { CONTAINER_LAYOUT_FULL, CONTAINER_LAYOUT_COMPACT };
enum container_layout_mode container_layout_for_height(int height);

/* Fixed views: all 36 player slots, or up to 27 container slots + hotbar.
 * Allocate one instance per player. Focus is remembered separately per tab.
 *
 * UI card 02 round 2 (Sol R-UI02a P2-4), FROZEN for cards 13/14/15:
 * CONTAINER_COMPACT_SLOTS is the descriptor capacity of one view: one
 * 27-slot storage page (a Q7 Large Chest half) + the 27 bag slots + the 9
 * live hotbar cells = 63 (it was 45). add_slot asserts the bound; nothing
 * is clamped. CONTAINER_COMPACT_VIEWS is the most pages a view remembers
 * focus for. */
#define CONTAINER_COMPACT_SLOTS 63
#define CONTAINER_COMPACT_VIEWS 3
/* The tab strip of a LOCKED paged view (w == 0: none), pane-local pixels,
 * set by the view's own fill arm (the card that moves the screen): the
 * strip box, the gap, MENU_TAB_ARROWS / MENU_TAB_DOTS, and one tab width
 * per page (0 = that page has no tab on screen). The painter and the
 * pointer both lay it out with container_compact_tab_strip. */
struct container_compact_tabs {
	int16_t x, y, w, h;
	uint8_t gap, flags;
	uint8_t width[CONTAINER_COMPACT_VIEWS];
};
struct container_compact {
	struct container_menu menu;
	struct container_slot slots[CONTAINER_COMPACT_SLOTS];
	size_t count, main_base, storage_count;
	unsigned view, view_count;
	size_t selection[CONTAINER_COMPACT_VIEWS];
	int width, height;
	enum window_type type;
	bool active;
	struct container_compact_tabs tabs;
	/* DESIGN-BUILD 11-22: which split half this view is drawn in
	 * (CONTAINER_COMPACT_PANE_*); full screen ignores it. */
	uint8_t pane;
};

/* ---- DESIGN-BUILD 11-22: the r20 / r21 split pictures --------------------
 * (maintainer ruling 2026-11-22: r20-fable-chest-split, -dchest-split,
 * -furnace-split, r21-fable-dispenser-split-2.) A split pane's chest, Large
 * Chest, furnace and dispenser are laid out in the 640-wide design frame
 * (x offset (width - 640) / 2) from the pane's first safe row `b`
 * (container_compact_pane_base): 24 in the UPPER pane (the TV's top edge),
 * 12 in the LOWER pane (under the seam). Two light boxes on rows b+7 ..
 * b+164; 30 px cells (dispenser 3x3: 40 px; furnace: Beta's art at 2x);
 * the hotbar is the 4th row INSIDE the Inventory box (b+121) -- the same 9
 * wire slots, still the menu's live row (menu.live_first / live_count), so
 * the pointer rule, the D-pad rule and every wire id are unchanged; the HUD
 * hotbar is not drawn. Hint row: glyphs on rows b+178 .. b+201.
 * container_compact_open is the LOWER pane. */
#define CONTAINER_COMPACT_PANE_LOWER 0u
#define CONTAINER_COMPACT_PANE_UPPER 1u
int container_compact_pane_base(const struct container_compact* view);
/* True for a view drawn in that look (split chest / furnace / dispenser). */
bool container_compact_split20(const struct container_compact* view);
/* The hint row's band of such a view, pane-local (strip rows b+176..b+203). */
struct gutil_button_bounds container_compact_split20_band(
	const struct container_compact* view);
/* The chest's name strip (name left, "x N" right), pane-local; width 0 for
 * the furnace and the dispenser (their name is in a title row). */
struct gutil_button_bounds container_compact_split20_name(
	const struct container_compact* view);

struct container_glyphs;
/* Does the input's pointer press hit the split inventory row's "Crafting" cell
 * (the page swap)? For the host's page_swap test, which runs before the
 * step resolves row clicks (Sol review 10-31 item 1). */
bool container_compact_row_page_swap(const struct container_compact*,
	const struct window_container*, const struct container_glyphs*,
	const struct container_input*);

/* The caller supplies glyphs resolved for THIS player/controller. Negative
 * glyphs hide an unbound action's symbol. Order matches the enum below. */
enum container_prompt { CONTAINER_PROMPT_QUICK, CONTAINER_PROMPT_PICK,
	CONTAINER_PROMPT_SPLIT, CONTAINER_PROMPT_DROP, CONTAINER_PROMPT_BACK,
	CONTAINER_PROMPT_PREVIOUS, CONTAINER_PROMPT_NEXT, CONTAINER_PROMPT_PAGE_SWAP,
	/* UI card 02: the owner's D-pad bindings, for the locked row's "Move"
	 * legend (container_row_layout_locked). Appended; order above unchanged. */
	CONTAINER_PROMPT_UP, CONTAINER_PROMPT_DOWN, CONTAINER_PROMPT_LEFT,
	CONTAINER_PROMPT_RIGHT,
	CONTAINER_PROMPT_COUNT };
struct container_glyphs { int symbols[CONTAINER_PROMPT_COUNT]; };
/* The glyphs as a prompt frame (unlisted roles -1) for the shared hint row. */
void container_compact_glyph_frame(const struct container_glyphs* glyphs,
	struct input_player_frame* frame);
void container_compact_active_glyphs(struct container_glyphs* glyphs);
/* critique-1028: the same, from `player`'s OWN prompt frame (a split pane
 * must never borrow player 1's controller family). */
void container_compact_owner_glyphs(unsigned player,
	struct container_glyphs* glyphs);
/* ui-build-1026/T13 (approved V1, design-round-1026e): the personal
 * inventory's page header "Inventory | Crafting", active page marked. It
 * carries NO glyph -- the page-swap hint lives only in the bottom legend
 * (maintainer 2026-10-27). `light` = drawn over the washed world (full
 * layout), otherwise ink on the paper panel (split). Returns drawn width. */
int container_page_header_width(bool light);
int container_page_header(int x, int y, bool crafting, bool light);
/* ci-1101/07: the header's y inside its 480 (full) / 240 (split) pane. Full
 * screen it sits in the TV-safe band -- top >= 24, the same margin the
 * bottom hint row keeps (GUTIL_HINT_BOTTOM_FULL); B3 had moved it to 10 and
 * the real Wii lost the top half of the glyphs to overscan. The header is
 * CONTAINER_PAGE_HEADER_H tall (16 px glyphs + the 2 px underline at y+18);
 * the split ink plate starts 3 px above y. */
#define CONTAINER_PAGE_HEADER_H 20
int container_page_header_y(bool full);
/* Kept for the compact notice contract: the notice reservation starts at
 * this + 24 + 8, i.e. 8 px after the split page header's right edge. The
 * T12/T13 header has no Previous/Next glyphs any more. */
int container_compact_inventory_next_x(bool crafting_view);
void container_compact_player_glyphs(struct container_glyphs* glyphs,
	const struct input_player_frame* frame);

bool container_compact_open(struct container_compact* view,
	enum window_type type, size_t slot_count, size_t hotbar,
	int width, int height);
bool container_compact_open_pane(struct container_compact* view,
	enum window_type type, size_t slot_count, size_t hotbar,
	int width, int height, unsigned pane);
/* Directional focus on `slot`, switching to the view that shows it. */
bool container_compact_focus_slot(struct container_compact* view, size_t slot);
/* Returns true when close was sent. Input is viewport-local and already
 * assigned to the player. The caller owns screen transitions and transport. */
bool container_compact_step(struct container_compact* view,
	struct window_container* wc, uint8_t window,
	const struct container_input* input, float dt,
	container_send_fn send, void* user);
/* Draw in framebuffer coordinates. All content stays inside the supplied
 * view rectangle; no viewport/scissor state is changed behind the caller. */
void container_compact_render(const struct container_compact* view,
	struct window_container* wc, int x, int y,
	const struct container_glyphs* glyphs);

/* UI card 02: the light boxes this view draws, pane-local (the dispenser:
 * one box full screen, machine + bag boxes side by side in a split pane).
 * Round 2 (lead ruling on P2-3): a split pane keeps its outer margin like
 * card 01's panes do (menu_safe_local, MENU_SAFE_OUTER_Y): the boxes start
 * at pane row 24, in BOTH panes -- the view is pane-local and is laid out
 * once, exactly as screen_confirm lays every split pane out.
 * Returns the count (0 for a view that has not moved to the locked look).
 * The painter draws exactly these; the notice composition reads them. */
int container_compact_boxes(const struct container_compact* view,
	struct gutil_button_bounds* out); /* out[2] */

/* ---- UI card 02 round 2: the pointer controls of a LOCKED view -----------
 * FROZEN for cards 13/14/15. A view is "locked" once its fill arm declares a
 * live hotbar row (menu.live_count != 0). For such a view the hint row and
 * the tab strip are ONE layout, used by the painter and by
 * container_compact_step alike -- nothing here names a window type:
 *   row    container_row_layout_locked(kind of the view, held,
 *          paged = view_count > 1) in the pane's gameplay hint strip;
 *   tabs   view->tabs through menu_tab_strip_layout, active = view->view.
 * container_compact_control_at: the control under a pane-local point --
 * CONTAINER_COMPACT_CONTROL_ROW + row item (fills `actions`), _PREV, _NEXT,
 * _TAB + page -- or CONTAINER_CONTROL_NONE. Never the Move legend, never a
 * page dot. container_compact_step feeds it to the pointer rule
 * (container_menu_control_press): a rested, fresh A on a tab shows that
 * page, on an arrow or the row's Tab cell steps one page, on Close closes;
 * none of them ever clicks a slot. The legacy header boxes (the chest's
 * "<" ">" rectangles, the 16..48 Prev/Next band) are hit-tested ONLY for a
 * view that is not locked yet.
 * container_compact_controls_draw paints exactly those rectangles: the row,
 * then the strip (`labels` as gutil_tab_strip_draw; NULL = none). A locked
 * painter calls it instead of container_row_draw. */
#define CONTAINER_COMPACT_CONTROL_ROW 0
#define CONTAINER_COMPACT_CONTROL_PREV 16
#define CONTAINER_COMPACT_CONTROL_NEXT 17
#define CONTAINER_COMPACT_CONTROL_SORT 18
#define CONTAINER_COMPACT_CONTROL_TAB 32
struct menu_tab_strip;
bool container_compact_locked(const struct container_compact* view);
void container_compact_sort_layout(struct container_compact* view,
	const struct window_container* wc);
/* False (and an empty strip) when the view has no strip: not locked, one
 * page, or no box declared. (x, y) = the pane's origin. */
bool container_compact_tab_strip(const struct container_compact* view, int x,
	int y, struct menu_tab_strip* out);
int container_compact_control_at(const struct container_compact* view,
	bool held, const struct input_player_frame* frame, float px, float py,
	enum container_row_action actions[CONTAINER_ROW_LOCKED_ITEMS]);
void container_compact_controls_draw(const struct container_compact* view,
	bool held, const struct input_player_frame* frame, int x, int y,
	const char* const* labels);

/* Notice bounds share the actual header controls and Sort entry. */
void container_compact_notice_bounds(const struct container_compact*,
 const struct window_container*, int desired_width, struct gutil_button_bounds*);

void container_inventory_render(const struct container_compact*,struct window_container*,
 int x,int y,const struct input_player_frame*);
/* UI card 13: the portrait (black well + player model) at x,y,w,h with the
 * caller's look; container_inventory_render's own portrait uses it too.
 * PARITY-HANDSON: the look is Beta's (portrait_look.h, GuiInventory.java:
 * 40-55): the whole figure pitched about its feet, the body turned, the head
 * turned and pitched again relative to the body. */
struct portrait_look;
void container_inventory_portrait(struct window_container*,int x,int y,int w,int h,
 const struct portrait_look* look);
/* DESIGN-BUILD 11-22 (maintainer ruling: every split armour placeholder shows
 * the glyph of its piece, never a blank cell). The glyph of armour piece
 * 0..3 (helmet, chestplate, leggings, boots) inside an EMPTY extent x extent
 * cell at x, y, from the active pack's own items.png: Beta's slot outline
 * (column 15, rows 0..3) drawn dark when the pack has it (a pack made from
 * the player's own Beta jar), else that pack's own armour item icon
 * (column 2, rows 0..3) drawn as a dark ghost -- the bundled packs carry no
 * outline sprites. Which one is decided once per pack load, not per frame.
 * No new art, no extra texture. */
void container_armour_ghost(int x, int y, int extent, int piece);
/* PARITY-HANDSON: the inventory portrait's Beta look (portrait_look_at)
 * from this owner's viewport-local focus. The rule for every menu figure:
 * the IR pointer while it owns the focus (on screen, last moved), else the
 * centre of the slot the D-pad / stick focus is on, else Beta's reference
 * point itself (all angles 0, the figure faces you). */
void container_inventory_look(const struct container_compact*,struct portrait_look* out);

/* Adapter for the current single-player screen loop. The split-screen host
 * should use open/step/render above with its own input, window and glyphs. */
bool container_compact_screen_open(struct container_compact* view,
	uint8_t window, int width, int height);
void container_compact_screen_update(struct container_compact* view,
	uint8_t window, float dt);
void container_compact_screen_render(struct container_compact* view,
	uint8_t window);

/* Approved Manual Grid: one instance per owner, same authoritative slot RPCs.
 * UI card 13 r2 (R-UI13a H1): the locked look of the crafting station's
 * window box -- one light box with the REAL 2x2 / 3x3 + output and the 27
 * bag slots, NO hotbar row of its own: the owner's live HUD hotbar is the
 * row (card 02 frozen API, wire ids main_base + 27 + k of the ACTIVE
 * window). Full screen rows 58..343; a split pane rows 24..111 (above the
 * hearts block at 113), with the owner's HUD drawn. No pages: all 27 bag
 * slots are on screen. Hint cells act through the settled-pointer rule
 * (gutil_settled_activate); slots through the container's own rule. */
struct client_session;
struct manual_grid_layout {
 int box_x, box_y, box_w, box_h;
 int title_x, title_y, title_w, title_h; /* full: the title strip; split: text origin */
 int input_x, input_y, input_cell;
 int output_x, output_y, output_cell;
 int arrow_x, arrow_y, arrow_w, arrow_h;
 int bag_x, bag_y, bag_cell;
 int bag_title_x, bag_title_y;	/* split only; -1 full */
 int title_size;
};
void manual_grid_layout(unsigned grid,int width,int height,struct manual_grid_layout* out);
struct manual_grid {
 struct container_menu menu;
 struct container_slot slots[46]; /* 9 grid + output + 27 bag + 9 live (3x3) */
 size_t count;
 unsigned grid, owner_index;
 int width,height;
 bool active;
 const struct client_session* owner; /* whose HUD hotbar is the row */
 struct gutil_settle settle;	  /* the hint cells (pointer rule) */
 int settle_action;			  /* the action under the rested cell */
 bool pointer_valid;
 float pointer_x, pointer_y, pointer_angle;
 uint32_t status_key;			  /* status line: formatted on change only */
 char status[64];
 int16_t status_x;
};
void manual_grid_open(struct manual_grid*,const struct client_session* owner,unsigned grid,int width,int height);
/* True means return to the retained recipe, never close the window. */
bool manual_grid_step(struct manual_grid*,struct window_container*,uint8_t window,
 const struct container_input*,const struct container_glyphs*,float dt,container_send_fn,void*);
void manual_grid_render(const struct manual_grid*,struct window_container*,int x,int y,
 const struct container_glyphs*);

#endif
