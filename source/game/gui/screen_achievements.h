/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later. */
#ifndef GAME_GUI_SCREEN_ACHIEVEMENTS_H
#define GAME_GUI_SCREEN_ACHIEVEMENTS_H

#include "../../graphics/gui_util.h"
#include "menu_header.h"
#include "screen.h"

/* Presentation state only. Progress is read afresh through the owner query
 * API; selecting, Retry, Requirement and Back never mutate the module. */
struct achievements_board {
	bool open, visited, detail, pointer_available;
	uint8_t owner;
	int selected, depth, stack[16];
	bool stack_detail[16];
	struct gutil_menu_focus focus;
	enum gutil_menu_origin origin;
	int pointer_target;
	float pointer_x, pointer_y, pointer_angle;
	char profile[17];
	/* r20 full screen (DESIGN-BUILD 11-22): the first list row shown (a tab
	 * with more than ACHIEVEMENTS_LIST_ROWS entries scrolls) and whether the
	 * ONE highlight is on the box's Back button instead of a list row. */
	int list_first;
	bool back_focus;
};
/* r20 "achievements": the list shows four rows of 44 px, pitch 48. */
#define ACHIEVEMENTS_LIST_ROWS 4
/* UI-HANDSON (maintainer ruling 2026-11-23, idea A): a split pane shows the
 * same screen at pane size -- joined tabs on the box, the strip with the
 * player and the count, THREE list rows of 32 px (pitch 34) that follow the
 * highlight, the detail well; Back is in the hint row (Move / Tab / Back).
 * In the 640 frame, rows from the pane base b (menu_pane_base: 24 in the top
 * pane, 12 in the bottom one): tabs (52..,b,*,28), box (42,b+28,556,144),
 * strip (54,b+36,532,24), rows (56,b+64+34k,270,32), scroll (328,b+64,6,100),
 * detail (336,b+64,248,100). Player 1 owns the top pane, Player 2 the bottom
 * one (the owner decides, as on the pane's options pages). */
#define ACHIEVEMENTS_PANE_ROWS 3
#define ACHIEVEMENTS_PANE_API 1
enum achievements_availability {
	ACHIEVEMENTS_READY,
	ACHIEVEMENTS_LOADING,
	ACHIEVEMENTS_UNAVAILABLE,
	ACHIEVEMENTS_ERROR
};
enum achievement_visual_state {
	ACHIEVEMENT_LOCKED,
	ACHIEVEMENT_AVAILABLE,
	ACHIEVEMENT_EARNED,
	ACHIEVEMENT_UNKNOWN
};
struct achievements_row {
	uint16_t icon_item;
	int8_t parent;
	bool special, unlocked, can_unlock;
};
struct achievements_data {
	enum achievements_availability state;
	int earned;
	struct achievements_row rows[16];
	char message[112];
};
struct achievements_layout {
	bool split;
	enum menu_pane pane; /* MENU_PANE_FULL when !split */
	int list_rows;       /* rows the list shows: 4 full screen, 3 in a pane */
	struct menu_rect view, panel, header, chips[2], tabs[4];
	struct menu_rect list_header, rows[6], detail, tiles[7], arrows[2];
	struct menu_rect title, howto,
		requires,
	legend, requirement, back;
	/* r20 full screen: the Back button in the box, the list's scroll track
	 * (drawn only when the open tab has more rows than fit) and the tab
	 * count line ("Basics 1 of 3", 14 px). */
	struct menu_rect back_button, scroll, tab_count;
};
struct achievements_glyphs {
	int browse, requirement, back, previous, next;
};
enum achievements_action {
	ACHIEVEMENTS_NONE,
	ACHIEVEMENTS_BACK,
	ACHIEVEMENTS_RESUME
};

extern struct screen screen_achievements;
struct achievements_board* screen_achievements_owner(unsigned owner);
void screen_achievements_open(struct achievements_board*, unsigned owner);
void screen_achievements_read(unsigned owner, struct achievements_data*);
enum achievement_visual_state
screen_achievements_state(const struct achievements_data*, int id);
void screen_achievements_layout(struct achievements_layout*, int x, int y,
								int width, int height);
/* The same for a named pane (a view under 480 rows): the plain form is the
 * top pane; the screen itself takes the pane from the board's owner. */
void screen_achievements_layout_pane(struct achievements_layout*,
									 enum menu_pane pane, int x, int y,
									 int width, int height);
/* The pane's detail well: which lines are drawn and where (pure; the painter
 * uses the same numbers). Four 20-px lines fit from the well's top + 8. The
 * instruction always shows in full and the state word always shows; the name
 * (also on the lit list row) and the last line ("Needs: <parent>" for a
 * locked achievement, else the page count) show only while there is room.
 * A y of -1 = that line is not drawn. Returns false when `d` is not ready. */
struct achievements_pane_flow {
	int name_y, state_y, howto_y, howto_lines, last_y;
	bool last_is_needs;
};
bool screen_achievements_pane_flow(const struct achievements_data* d, int id,
								   const struct achievements_layout* l,
								   struct achievements_pane_flow* out);
/* The font size (16 or 14) a list row's name is drawn at so it stays on one
 * line inside `room` pixels. */
int screen_achievements_row_name_size(int id, int room);
int screen_achievements_tab_of(int id);
int screen_achievements_tab_count(int tab);
int screen_achievements_tab_id(int tab, int row);
const char* screen_achievements_tab_name(int tab);
const char* screen_achievements_name(int id);
int screen_achievements_ribbon_first(int selected);
/* r20 full screen: the first list row drawn for this board (0 unless the
 * open tab scrolls); the selected row is always inside the window. */
int screen_achievements_list_first(const struct achievements_board*);
/* r20 full screen, the detail well's text flow for achievement `id` in the
 * layout `l` (pure; the painter uses the same numbers): the y of the state
 * word, the first instruction line, the relation line ("Next: ..." /
 * "Requires: ...", *relation_lines may be 0) and the tab count line. The
 * picture's rows are the minimums (state +38, instruction +70, relation
 * +114, count +156 from the well's top); longer copy pushes the rows below
 * it down, never over each other. Returns false when `d` is not ready. */
struct achievements_detail_flow {
	int name_lines, state_y, howto_y, howto_lines, relation_y, relation_lines,
		count_y;
};
bool screen_achievements_detail_flow(const struct achievements_data* d, int id,
									 const struct achievements_layout* l,
									 struct achievements_detail_flow* out);
struct achievements_glyphs
screen_achievements_glyphs(const struct input_player_frame*);
enum achievements_action
screen_achievements_update_owned(struct achievements_board*,
								 const struct input_player_frame*, int x, int y,
								 int width, int height);
/* Uses the caller's GUI projection and owner scissor, as main's per-view
 * menu painter does. Coordinates are local to that projection. */
void screen_achievements_render_owned(const struct achievements_board*,
									  const struct input_player_frame*, int x,
									  int y, int width, int height);
void screen_achievements_return_pause(void);
/* The parent owns pause/resume authority and its remembered row. */
void screen_pause_restore_achievements(void);
bool screen_pause_achievements_focused(void);
bool screen_pause_resume_game(void);
#ifdef CAVEWII_CLIENT_INTERFACE_TEST
void screen_achievements_test_icon(uint16_t item, bool locked, int x, int y,
								   int size);
/* The hint row the last render drew (10-31). */
struct gutil_hint_row;
const struct gutil_hint_row* screen_achievements_test_row(void);
#endif

#endif
